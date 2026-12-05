/*
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

package io.github.yoofa.wifip2p;

import android.Manifest;
import android.annotation.SuppressLint;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.location.LocationManager;
import android.net.NetworkInfo;
import android.net.wifi.WpsInfo;
import android.net.wifi.p2p.WifiP2pConfig;
import android.net.wifi.p2p.WifiP2pDevice;
import android.net.wifi.p2p.WifiP2pDeviceList;
import android.net.wifi.p2p.WifiP2pGroup;
import android.net.wifi.p2p.WifiP2pInfo;
import android.net.wifi.p2p.WifiP2pManager;
import android.net.wifi.p2p.WifiP2pWfdInfo;
import android.os.Build;
import android.os.HandlerThread;

import io.github.yoofa.ContextUtils;
import io.github.yoofa.Logging;

import org.jni_zero.CalledByNative;
import org.jni_zero.JniType;
import org.jni_zero.NativeMethods;

import java.io.BufferedReader;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.NetworkInterface;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collection;
import java.util.Enumeration;
import java.util.List;
import java.util.Locale;

/**
 * Thin Android Framework adapter around {@link WifiP2pManager}. All P2P state management and
 * business rules live in C++ {@code AndroidWifiP2pManager}.
 */
public final class WifiP2pBridge {
    private static final String TAG = "WifiP2pBridge";

    // Mirrors ave::status_t values in base/errors.h.
    private static final int STATUS_OK = 0;
    private static final int STATUS_PERM_DENIED = -1; // -EPERM
    private static final int STATUS_NO_INIT = -19; // -ENODEV
    private static final int STATUS_BAD_VALUE = -22; // -EINVAL
    private static final int STATUS_NOT_SUPPORTED = -95; // -EOPNOTSUPP

    private static final String PERM_CONFIGURE_WIFI_DISPLAY =
            "android.permission.CONFIGURE_WIFI_DISPLAY";

    private final Context appContext;
    private final Object nativeLock = new Object();
    private final Object deviceNameLock = new Object();
    private long nativeHandle;

    private WifiP2pManager wifiP2pManager;
    private WifiP2pManager.Channel channel;
    private HandlerThread callbackThread;
    private BroadcastReceiver receiver;
    private boolean receiverRegistered;
    private volatile boolean p2pEnabled;
    private String pendingDeviceName;
    private boolean retryDeviceNameOnP2pEnabled;

    private WifiP2pBridge(Context context, long nativeHandle) {
        this.appContext = context.getApplicationContext();
        this.nativeHandle = nativeHandle;
    }

    @CalledByNative
    static WifiP2pBridge create(long nativeHandle) {
        Context context = ContextUtils.getApplicationContext();
        if (context == null) {
            Logging.e(TAG, "ContextUtils.getApplicationContext() is null");
            return null;
        }
        return new WifiP2pBridge(context, nativeHandle);
    }

    @CalledByNative
    int start() {
        int permCheck = checkBaseWifiPermissions();
        if (permCheck != STATUS_OK) {
            return permCheck;
        }

        wifiP2pManager = (WifiP2pManager) appContext.getSystemService(Context.WIFI_P2P_SERVICE);
        if (wifiP2pManager == null) {
            return STATUS_NOT_SUPPORTED;
        }

        callbackThread = new HandlerThread("ave-p2p-fwk");
        callbackThread.start();

        channel =
                wifiP2pManager.initialize(
                        appContext,
                        callbackThread.getLooper(),
                        new WifiP2pManager.ChannelListener() {
                            @Override
                            public void onChannelDisconnected() {
                                notifyChannelDisconnected();
                            }
                        });
        if (channel == null) {
            quitCallbackThread();
            return STATUS_NO_INIT;
        }

        registerBroadcastReceiver();
        requestInitialState();
        return STATUS_OK;
    }

    @CalledByNative
    void stop() {
        synchronized (nativeLock) {
            nativeHandle = 0;
        }
        synchronized (deviceNameLock) {
            pendingDeviceName = null;
            retryDeviceNameOnP2pEnabled = false;
        }
        p2pEnabled = false;
        unregisterBroadcastReceiver();
        if (channel != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.O_MR1) {
            try {
                channel.close();
            } catch (RuntimeException e) {
                Logging.w(TAG, "Channel.close() threw: " + e.getMessage());
            }
            channel = null;
        }
        wifiP2pManager = null;
        quitCallbackThread();
    }

    @CalledByNative
    int setDeviceName(@JniType("std::string") String name) {
        if (name == null || name.isEmpty()) {
            return STATUS_BAD_VALUE;
        }
        if (name.getBytes(StandardCharsets.UTF_8).length > 32) {
            return STATUS_BAD_VALUE;
        }
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        synchronized (deviceNameLock) {
            pendingDeviceName = name;
            retryDeviceNameOnP2pEnabled = false;
        }
        return invokeSetDeviceName(name, /* allowRetry= */ true);
    }

    private int invokeSetDeviceName(final String name, final boolean allowRetry) {
        final WifiP2pManager mgr = wifiP2pManager;
        final WifiP2pManager.Channel ch = channel;
        if (mgr == null || ch == null) {
            return STATUS_NO_INIT;
        }

        final Method setDeviceNameMethod;
        try {
            setDeviceNameMethod =
                    WifiP2pManager.class.getMethod(
                            "setDeviceName",
                            WifiP2pManager.Channel.class,
                            String.class,
                            WifiP2pManager.ActionListener.class);
        } catch (NoSuchMethodException e) {
            Logging.w(TAG, "WifiP2pManager.setDeviceName is unavailable: " + e.getMessage());
            return STATUS_NOT_SUPPORTED;
        }

        WifiP2pManager.ActionListener listener =
                new WifiP2pManager.ActionListener() {
                    @Override
                    public void onSuccess() {
                        synchronized (deviceNameLock) {
                            if (name.equals(pendingDeviceName)) {
                                pendingDeviceName = null;
                                retryDeviceNameOnP2pEnabled = false;
                            }
                        }
                        Logging.d(TAG, "setDeviceName succeeded: " + name);
                        synchronized (nativeLock) {
                            if (nativeHandle != 0) {
                                WifiP2pBridgeJni.get()
                                        .onActionSucceeded(nativeHandle, "setDeviceName");
                            }
                        }
                    }

                    @Override
                    public void onFailure(int reason) {
                        boolean willRetry = false;
                        if (allowRetry && (!p2pEnabled || reason == WifiP2pManager.BUSY)) {
                            synchronized (deviceNameLock) {
                                if (name.equals(pendingDeviceName)) {
                                    retryDeviceNameOnP2pEnabled = true;
                                    willRetry = true;
                                }
                            }
                        }
                        Logging.w(
                                TAG,
                                "setDeviceName failed: name="
                                        + name
                                        + ", reason="
                                        + reason
                                        + (willRetry ? " (will retry when P2P is enabled)" : ""));
                    }
                };

        try {
            setDeviceNameMethod.invoke(mgr, ch, name, listener);
            return STATUS_OK;
        } catch (IllegalAccessException e) {
            Logging.w(TAG, "setDeviceName reflection access denied: " + e.getMessage());
            return STATUS_NOT_SUPPORTED;
        } catch (InvocationTargetException e) {
            Throwable cause = e.getCause();
            if (cause instanceof SecurityException) {
                Logging.w(TAG, "setDeviceName SecurityException: " + cause.getMessage());
                return STATUS_PERM_DENIED;
            }
            if (cause instanceof IllegalArgumentException) {
                Logging.w(TAG, "setDeviceName IllegalArgumentException: " + cause.getMessage());
                return STATUS_BAD_VALUE;
            }
            Logging.w(
                    TAG,
                    "setDeviceName threw: " + (cause != null ? cause.toString() : e.toString()));
            return STATUS_NOT_SUPPORTED;
        } catch (RuntimeException e) {
            Logging.w(TAG, "setDeviceName failed unexpectedly: " + e.getMessage());
            return STATUS_NOT_SUPPORTED;
        }
    }

    private void maybeRetryPendingDeviceName(String currentDeviceName) {
        final String nameToApply;
        synchronized (deviceNameLock) {
            if (!retryDeviceNameOnP2pEnabled || pendingDeviceName == null) {
                return;
            }
            if (currentDeviceName != null && currentDeviceName.equals(pendingDeviceName)) {
                pendingDeviceName = null;
                retryDeviceNameOnP2pEnabled = false;
                return;
            }
            retryDeviceNameOnP2pEnabled = false;
            nameToApply = pendingDeviceName;
        }
        Logging.d(TAG, "Retrying setDeviceName now that P2P is enabled: " + nameToApply);
        invokeSetDeviceName(nameToApply, /* allowRetry= */ false);
    }

    @CalledByNative
    @SuppressLint("MissingPermission")
    int setWfdInfo(
            boolean enabled,
            int deviceType,
            boolean sessionAvailable,
            boolean coupledSource,
            boolean coupledSink,
            boolean contentProtection,
            int controlPort,
            int maxThroughput,
            boolean hasR2,
            int r2DeviceType) {
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) {
            return STATUS_NOT_SUPPORTED;
        }
        if (hasR2 && Build.VERSION.SDK_INT < Build.VERSION_CODES.S) {
            return STATUS_NOT_SUPPORTED;
        }
        if (appContext.checkSelfPermission(PERM_CONFIGURE_WIFI_DISPLAY)
                != PackageManager.PERMISSION_GRANTED) {
            return STATUS_PERM_DENIED;
        }

        WifiP2pWfdInfo wfdInfo = new WifiP2pWfdInfo();
        wfdInfo.setEnabled(enabled);
        if (enabled) {
            if (!wfdInfo.setDeviceType(deviceType)) {
                return STATUS_BAD_VALUE;
            }
            wfdInfo.setSessionAvailable(sessionAvailable);
            wfdInfo.setCoupledSinkSupportAtSource(coupledSource);
            wfdInfo.setCoupledSinkSupportAtSink(coupledSink);
            wfdInfo.setContentProtectionSupported(contentProtection);
            wfdInfo.setControlPort(controlPort);
            wfdInfo.setMaxThroughput(maxThroughput);
            if (hasR2 && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                if (!wfdInfo.setR2DeviceType(r2DeviceType)) {
                    return STATUS_BAD_VALUE;
                }
            }
        }

        try {
            wifiP2pManager.setWfdInfo(channel, wfdInfo, createActionListener("setWfdInfo"));
            return STATUS_OK;
        } catch (SecurityException se) {
            Logging.w(TAG, "setWfdInfo SecurityException: " + se.getMessage());
            return STATUS_PERM_DENIED;
        }
    }

    @CalledByNative
    @SuppressLint("MissingPermission")
    int discoverPeers() {
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        int perm = checkDiscoveryPermissions();
        if (perm != STATUS_OK) {
            return perm;
        }
        try {
            wifiP2pManager.discoverPeers(channel, createActionListener("discoverPeers"));
            return STATUS_OK;
        } catch (SecurityException se) {
            Logging.w(TAG, "discoverPeers SecurityException: " + se.getMessage());
            return STATUS_PERM_DENIED;
        }
    }

    @CalledByNative
    int stopPeerDiscovery() {
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        try {
            wifiP2pManager.stopPeerDiscovery(channel, createActionListener("stopPeerDiscovery"));
            return STATUS_OK;
        } catch (SecurityException se) {
            return STATUS_PERM_DENIED;
        }
    }

    @CalledByNative
    @SuppressLint("MissingPermission")
    int startListening() {
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) {
            return STATUS_NOT_SUPPORTED;
        }
        int perm = checkDiscoveryPermissions();
        if (perm != STATUS_OK) {
            return perm;
        }
        try {
            wifiP2pManager.startListening(channel, createActionListener("startListening"));
            return STATUS_OK;
        } catch (SecurityException se) {
            return STATUS_PERM_DENIED;
        }
    }

    @CalledByNative
    int stopListening() {
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU) {
            return STATUS_NOT_SUPPORTED;
        }
        try {
            wifiP2pManager.stopListening(channel, createActionListener("stopListening"));
            return STATUS_OK;
        } catch (SecurityException se) {
            return STATUS_PERM_DENIED;
        }
    }

    @CalledByNative
    @SuppressLint("MissingPermission")
    int connect(
            @JniType("std::string") String peerAddress,
            int wpsMethod,
            @JniType("std::string") String pin,
            int groupOwnerIntent) {
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        int perm = checkDiscoveryPermissions();
        if (perm != STATUS_OK) {
            return perm;
        }

        WifiP2pConfig config = new WifiP2pConfig();
        config.deviceAddress = peerAddress;
        config.wps = new WpsInfo();
        switch (wpsMethod) {
            case 1: // kDisplay
                config.wps.setup = WpsInfo.DISPLAY;
                if (pin != null && !pin.isEmpty()) {
                    config.wps.pin = pin;
                }
                break;
            case 2: // kKeypad
                config.wps.setup = WpsInfo.KEYPAD;
                config.wps.pin = pin != null ? pin : "";
                break;
            case 0: // kPbc
            default:
                config.wps.setup = WpsInfo.PBC;
                break;
        }
        if (groupOwnerIntent >= 0 && groupOwnerIntent <= 15) {
            config.groupOwnerIntent = groupOwnerIntent;
        }

        try {
            wifiP2pManager.connect(channel, config, createActionListener("connect"));
            return STATUS_OK;
        } catch (SecurityException se) {
            return STATUS_PERM_DENIED;
        }
    }

    @CalledByNative
    int cancelConnect() {
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        try {
            wifiP2pManager.cancelConnect(channel, createActionListener("cancelConnect"));
            return STATUS_OK;
        } catch (SecurityException se) {
            return STATUS_PERM_DENIED;
        }
    }

    @CalledByNative
    int removeGroup() {
        if (wifiP2pManager == null || channel == null) {
            return STATUS_NO_INIT;
        }
        try {
            wifiP2pManager.removeGroup(channel, createActionListener("removeGroup"));
            return STATUS_OK;
        } catch (SecurityException se) {
            return STATUS_PERM_DENIED;
        }
    }

    @CalledByNative
    void refreshConnectionState() {
        if (wifiP2pManager == null || channel == null) {
            return;
        }
        requestGroupAndConnectionDetails();
    }

    @CalledByNative
    boolean canResolveGoClientIp() {
        // Android 15+ (API 35) exposes WifiP2pDevice.getIpAddress() on GO client list;
        // Android < 10 (API < 29) allows reading /proc/net/arp on the P2P interface.
        return Build.VERSION.SDK_INT >= 35 || Build.VERSION.SDK_INT < Build.VERSION_CODES.Q;
    }

    private int checkBaseWifiPermissions() {
        if (appContext.checkSelfPermission(Manifest.permission.ACCESS_WIFI_STATE)
                        != PackageManager.PERMISSION_GRANTED
                || appContext.checkSelfPermission(Manifest.permission.CHANGE_WIFI_STATE)
                        != PackageManager.PERMISSION_GRANTED) {
            return STATUS_PERM_DENIED;
        }
        return STATUS_OK;
    }

    private int checkDiscoveryPermissions() {
        int base = checkBaseWifiPermissions();
        if (base != STATUS_OK) {
            return base;
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            boolean hasNearby =
                    appContext.checkSelfPermission(Manifest.permission.NEARBY_WIFI_DEVICES)
                            == PackageManager.PERMISSION_GRANTED;
            if (hasNearby) {
                return STATUS_OK;
            }
        }
        boolean hasFineLocation =
                appContext.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION)
                        == PackageManager.PERMISSION_GRANTED;
        if (!hasFineLocation) {
            return STATUS_PERM_DENIED;
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            LocationManager lm =
                    (LocationManager) appContext.getSystemService(Context.LOCATION_SERVICE);
            if (lm != null && !lm.isLocationEnabled()) {
                return STATUS_PERM_DENIED;
            }
        }
        return STATUS_OK;
    }

    private WifiP2pManager.ActionListener createActionListener(final String opName) {
        return new WifiP2pManager.ActionListener() {
            @Override
            public void onSuccess() {
                synchronized (nativeLock) {
                    if (nativeHandle != 0) {
                        WifiP2pBridgeJni.get().onActionSucceeded(nativeHandle, opName);
                    }
                }
            }

            @Override
            public void onFailure(int reason) {
                synchronized (nativeLock) {
                    if (nativeHandle != 0) {
                        WifiP2pBridgeJni.get().onActionFailed(nativeHandle, opName, reason);
                    }
                }
            }
        };
    }

    private void registerBroadcastReceiver() {
        IntentFilter filter = new IntentFilter();
        filter.addAction(WifiP2pManager.WIFI_P2P_STATE_CHANGED_ACTION);
        filter.addAction(WifiP2pManager.WIFI_P2P_PEERS_CHANGED_ACTION);
        filter.addAction(WifiP2pManager.WIFI_P2P_CONNECTION_CHANGED_ACTION);
        filter.addAction(WifiP2pManager.WIFI_P2P_THIS_DEVICE_CHANGED_ACTION);

        receiver =
                new BroadcastReceiver() {
                    @Override
                    public void onReceive(Context context, Intent intent) {
                        handleBroadcast(intent);
                    }
                };
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            appContext.registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED);
        } else {
            appContext.registerReceiver(receiver, filter);
        }
        receiverRegistered = true;
    }

    private void unregisterBroadcastReceiver() {
        if (receiverRegistered && receiver != null) {
            try {
                appContext.unregisterReceiver(receiver);
            } catch (IllegalArgumentException ignored) {
                // Already unregistered.
            }
            receiverRegistered = false;
            receiver = null;
        }
    }

    private void quitCallbackThread() {
        if (callbackThread != null) {
            callbackThread.quitSafely();
            callbackThread = null;
        }
    }

    @SuppressLint("MissingPermission")
    private void requestInitialState() {
        if (wifiP2pManager == null || channel == null) {
            return;
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q
                && checkDiscoveryPermissions() == STATUS_OK) {
            try {
                wifiP2pManager.requestDeviceInfo(
                        channel,
                        new WifiP2pManager.DeviceInfoListener() {
                            @Override
                            public void onDeviceInfoAvailable(WifiP2pDevice device) {
                                if (device != null) {
                                    notifyLocalDevice(device);
                                }
                            }
                        });
            } catch (SecurityException ignored) {
                // Ignored until permissions are granted.
            }
        }
    }

    @SuppressWarnings("deprecation")
    private void handleBroadcast(Intent intent) {
        if (intent == null || intent.getAction() == null) {
            return;
        }
        String action = intent.getAction();
        if (WifiP2pManager.WIFI_P2P_STATE_CHANGED_ACTION.equals(action)) {
            int state =
                    intent.getIntExtra(
                            WifiP2pManager.EXTRA_WIFI_STATE,
                            WifiP2pManager.WIFI_P2P_STATE_DISABLED);
            boolean enabled = (state == WifiP2pManager.WIFI_P2P_STATE_ENABLED);
            p2pEnabled = enabled;
            synchronized (nativeLock) {
                if (nativeHandle != 0) {
                    WifiP2pBridgeJni.get().onP2pStateChanged(nativeHandle, enabled);
                }
            }
            if (enabled) {
                maybeRetryPendingDeviceName(null);
            }
        } else if (WifiP2pManager.WIFI_P2P_PEERS_CHANGED_ACTION.equals(action)) {
            requestPeersSafe();
        } else if (WifiP2pManager.WIFI_P2P_CONNECTION_CHANGED_ACTION.equals(action)) {
            WifiP2pInfo p2pInfo = intent.getParcelableExtra(WifiP2pManager.EXTRA_WIFI_P2P_INFO);
            WifiP2pGroup p2pGroup = intent.getParcelableExtra(WifiP2pManager.EXTRA_WIFI_P2P_GROUP);
            NetworkInfo netInfo = intent.getParcelableExtra(WifiP2pManager.EXTRA_NETWORK_INFO);
            if (p2pInfo != null && p2pInfo.groupFormed && p2pGroup != null) {
                deliverGroupAndConnectionSnapshot(p2pInfo, p2pGroup);
            } else if (netInfo != null
                    && !netInfo.isConnected()
                    && (p2pInfo == null || !p2pInfo.groupFormed)) {
                synchronized (nativeLock) {
                    if (nativeHandle != 0) {
                        WifiP2pBridgeJni.get().onGroupRemoved(nativeHandle);
                    }
                }
            } else {
                requestGroupAndConnectionDetails();
            }
        } else if (WifiP2pManager.WIFI_P2P_THIS_DEVICE_CHANGED_ACTION.equals(action)) {
            WifiP2pDevice device = intent.getParcelableExtra(WifiP2pManager.EXTRA_WIFI_P2P_DEVICE);
            if (device != null) {
                notifyLocalDevice(device);
                maybeRetryPendingDeviceName(device.deviceName);
            }
        }
    }

    @SuppressLint("MissingPermission")
    private void requestPeersSafe() {
        if (wifiP2pManager == null || channel == null) {
            return;
        }
        if (checkDiscoveryPermissions() != STATUS_OK) {
            return;
        }
        try {
            wifiP2pManager.requestPeers(
                    channel,
                    new WifiP2pManager.PeerListListener() {
                        @Override
                        public void onPeersAvailable(WifiP2pDeviceList peers) {
                            deliverPeerList(peers);
                        }
                    });
        } catch (SecurityException se) {
            Logging.w(TAG, "requestPeers SecurityException: " + se.getMessage());
        }
    }

    @SuppressLint("MissingPermission")
    private void requestGroupAndConnectionDetails() {
        final WifiP2pManager mgr = wifiP2pManager;
        final WifiP2pManager.Channel ch = channel;
        if (mgr == null || ch == null) {
            return;
        }
        mgr.requestConnectionInfo(
                ch,
                new WifiP2pManager.ConnectionInfoListener() {
                    @Override
                    public void onConnectionInfoAvailable(final WifiP2pInfo info) {
                        if (info == null || !info.groupFormed) {
                            synchronized (nativeLock) {
                                if (nativeHandle != 0) {
                                    WifiP2pBridgeJni.get().onGroupRemoved(nativeHandle);
                                }
                            }
                            return;
                        }
                        if (checkDiscoveryPermissions() != STATUS_OK) {
                            deliverGroupAndConnectionSnapshot(info, null);
                            return;
                        }
                        try {
                            mgr.requestGroupInfo(
                                    ch,
                                    new WifiP2pManager.GroupInfoListener() {
                                        @Override
                                        public void onGroupInfoAvailable(WifiP2pGroup group) {
                                            deliverGroupAndConnectionSnapshot(info, group);
                                        }
                                    });
                        } catch (SecurityException se) {
                            deliverGroupAndConnectionSnapshot(info, null);
                        }
                    }
                });
    }

    private void deliverPeerList(WifiP2pDeviceList peerList) {
        Collection<WifiP2pDevice> list =
                peerList != null ? peerList.getDeviceList() : new ArrayList<WifiP2pDevice>();
        int count = list.size();
        String[] addresses = new String[count];
        String[] names = new String[count];
        int[] statuses = new int[count];
        boolean[] groupOwners = new boolean[count];
        boolean[] wfdEnabled = new boolean[count];
        int[] wfdDeviceInfo = new int[count];
        int[] wfdCtrlPort = new int[count];
        int[] wfdMaxTp = new int[count];
        boolean[] wfdHasR2 = new boolean[count];
        int[] wfdR2Info = new int[count];

        int idx = 0;
        for (WifiP2pDevice dev : list) {
            addresses[idx] = dev.deviceAddress != null ? dev.deviceAddress : "";
            names[idx] = dev.deviceName != null ? dev.deviceName : "";
            statuses[idx] = dev.status;
            groupOwners[idx] = dev.isGroupOwner();
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                WifiP2pWfdInfo wfd = dev.getWfdInfo();
                if (wfd != null && wfd.isEnabled()) {
                    wfdEnabled[idx] = true;
                    wfdDeviceInfo[idx] = wfd.getDeviceInfo();
                    wfdCtrlPort[idx] = wfd.getControlPort();
                    wfdMaxTp[idx] = wfd.getMaxThroughput();
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && wfd.isR2Supported()) {
                        wfdHasR2[idx] = true;
                        wfdR2Info[idx] = wfd.getR2DeviceInfo();
                    }
                }
            }
            idx++;
        }

        synchronized (nativeLock) {
            if (nativeHandle != 0) {
                WifiP2pBridgeJni.get()
                        .onPeersUpdated(
                                nativeHandle,
                                addresses,
                                names,
                                statuses,
                                groupOwners,
                                wfdEnabled,
                                wfdDeviceInfo,
                                wfdCtrlPort,
                                wfdMaxTp,
                                wfdHasR2,
                                wfdR2Info);
            }
        }
    }

    private void deliverGroupAndConnectionSnapshot(WifiP2pInfo info, WifiP2pGroup group) {
        boolean isGo = info.isGroupOwner;
        String ifaceName =
                (group != null && group.getInterface() != null) ? group.getInterface() : "";
        String ssid =
                (group != null && group.getNetworkName() != null) ? group.getNetworkName() : "";
        int freqMhz = (group != null) ? group.getFrequency() : 0;

        String goDeviceAddr = "";
        if (group != null && group.getOwner() != null && group.getOwner().deviceAddress != null) {
            goDeviceAddr = group.getOwner().deviceAddress;
        }
        String goHostIp =
                (info.groupOwnerAddress != null && info.groupOwnerAddress.getHostAddress() != null)
                        ? info.groupOwnerAddress.getHostAddress()
                        : "";

        String localIfaceMac = queryInterfaceMac(ifaceName);
        String localIp = queryInterfaceIpv4(ifaceName);
        if (localIp.isEmpty() && isGo && !goHostIp.isEmpty()) {
            // When local device is GO, WifiP2pInfo.groupOwnerAddress is our own GO IPv4 address.
            localIp = goHostIp;
        }

        String peerDevAddr = "";
        String peerIp = "";
        int clientCount = 0;

        if (!isGo) {
            peerDevAddr = goDeviceAddr;
            if (!goHostIp.isEmpty() && !goHostIp.equals(localIp)) {
                peerIp = goHostIp;
            }
        } else if (group != null) {
            Collection<WifiP2pDevice> clients = group.getClientList();
            if (clients != null) {
                clientCount = clients.size();
                List<String> clientMacs = new ArrayList<>();
                for (WifiP2pDevice client : clients) {
                    if (client.deviceAddress != null && !client.deviceAddress.isEmpty()) {
                        if (peerDevAddr.isEmpty()) {
                            peerDevAddr = client.deviceAddress;
                        }
                        clientMacs.add(client.deviceAddress.toLowerCase(Locale.US));
                    }
                    if (Build.VERSION.SDK_INT >= 35 && peerIp.isEmpty()) {
                        InetAddress addr = client.getIpAddress();
                        if (addr != null && addr.getHostAddress() != null) {
                            String candidate = addr.getHostAddress();
                            if (!candidate.equals(localIp)) {
                                peerIp = candidate;
                                if (client.deviceAddress != null) {
                                    peerDevAddr = client.deviceAddress;
                                }
                            }
                        }
                    }
                }
                if (peerIp.isEmpty()
                        && Build.VERSION.SDK_INT < Build.VERSION_CODES.Q
                        && !ifaceName.isEmpty()) {
                    peerIp = queryLegacyArpPeerIp(ifaceName, localIp, clientMacs);
                }
            }
        }

        String goSummaryAddr = !goDeviceAddr.isEmpty() ? goDeviceAddr : goHostIp;

        synchronized (nativeLock) {
            if (nativeHandle != 0) {
                WifiP2pBridgeJni.get()
                        .onGroupAndConnectionUpdated(
                                nativeHandle,
                                isGo,
                                ifaceName,
                                ssid,
                                freqMhz,
                                localIfaceMac,
                                goSummaryAddr,
                                peerDevAddr,
                                localIp,
                                peerIp,
                                clientCount);
            }
        }
    }

    private void notifyLocalDevice(WifiP2pDevice device) {
        String name = device.deviceName != null ? device.deviceName : "";
        String addr = device.deviceAddress != null ? device.deviceAddress : "";
        synchronized (nativeLock) {
            if (nativeHandle != 0) {
                WifiP2pBridgeJni.get().onLocalDeviceChanged(nativeHandle, name, addr);
            }
        }
    }

    private void notifyChannelDisconnected() {
        synchronized (nativeLock) {
            if (nativeHandle != 0) {
                WifiP2pBridgeJni.get().onChannelDisconnected(nativeHandle);
            }
        }
    }

    private static String queryInterfaceIpv4(String ifaceName) {
        if (ifaceName == null || ifaceName.isEmpty()) {
            return "";
        }
        try {
            NetworkInterface nif = NetworkInterface.getByName(ifaceName);
            if (nif == null) {
                return "";
            }
            Enumeration<InetAddress> addrs = nif.getInetAddresses();
            while (addrs.hasMoreElements()) {
                InetAddress addr = addrs.nextElement();
                if (addr instanceof Inet4Address
                        && !addr.isLoopbackAddress()
                        && !addr.isAnyLocalAddress()) {
                    String host = addr.getHostAddress();
                    if (host != null) {
                        return host;
                    }
                }
            }
        } catch (IOException ignored) {
            // Interface may still be coming up.
        }
        return "";
    }

    private static String queryInterfaceMac(String ifaceName) {
        if (ifaceName == null || ifaceName.isEmpty()) {
            return "";
        }
        try {
            NetworkInterface nif = NetworkInterface.getByName(ifaceName);
            if (nif == null) {
                return "";
            }
            byte[] hw = nif.getHardwareAddress();
            if (hw == null || hw.length != 6) {
                return "";
            }
            return String.format(
                    Locale.US,
                    "%02x:%02x:%02x:%02x:%02x:%02x",
                    hw[0],
                    hw[1],
                    hw[2],
                    hw[3],
                    hw[4],
                    hw[5]);
        } catch (IOException ignored) {
            return "";
        }
    }

    private static String queryLegacyArpPeerIp(
            String ifaceName, String localIp, List<String> clientMacs) {
        String singleCandidate = "";
        int candidateCount = 0;
        try (BufferedReader reader =
                new BufferedReader(
                        new InputStreamReader(
                                new FileInputStream("/proc/net/arp"), StandardCharsets.UTF_8))) {
            String line = reader.readLine(); // skip header
            while ((line = reader.readLine()) != null) {
                String[] cols = line.trim().split("\\s+", -1);
                if (cols.length < 6) {
                    continue;
                }
                String ip = cols[0];
                String flags = cols[2];
                String mac = cols[3].toLowerCase(Locale.US);
                String dev = cols[5];
                if (!ifaceName.equals(dev)
                        || "0x0".equals(flags)
                        || "00:00:00:00:00:00".equals(mac)
                        || ip.equals(localIp)) {
                    continue;
                }
                if (clientMacs.contains(mac)) {
                    return ip;
                }
                singleCandidate = ip;
                candidateCount++;
            }
        } catch (IOException ignored) {
            return "";
        }
        return (candidateCount == 1) ? singleCandidate : "";
    }

    @NativeMethods
    interface Natives {
        void onP2pStateChanged(long handle, boolean enabled);

        void onLocalDeviceChanged(
                long handle,
                @JniType("std::string") String deviceName,
                @JniType("std::string") String deviceAddress);

        void onPeersUpdated(
                long handle,
                @JniType("std::vector<std::string>") String[] addresses,
                @JniType("std::vector<std::string>") String[] names,
                @JniType("std::vector<int32_t>") int[] statuses,
                @JniType("std::vector<bool>") boolean[] groupOwners,
                @JniType("std::vector<bool>") boolean[] wfdEnabled,
                @JniType("std::vector<int32_t>") int[] wfdDeviceInfo,
                @JniType("std::vector<int32_t>") int[] wfdCtrlPort,
                @JniType("std::vector<int32_t>") int[] wfdMaxThroughput,
                @JniType("std::vector<bool>") boolean[] wfdHasR2,
                @JniType("std::vector<int32_t>") int[] wfdR2DeviceInfo);

        void onGroupAndConnectionUpdated(
                long handle,
                boolean isGroupOwner,
                @JniType("std::string") String interfaceName,
                @JniType("std::string") String ssid,
                int frequencyMhz,
                @JniType("std::string") String localInterfaceMac,
                @JniType("std::string") String groupOwnerAddress,
                @JniType("std::string") String peerDeviceAddress,
                @JniType("std::string") String localIp,
                @JniType("std::string") String peerIp,
                int clientCount);

        void onGroupRemoved(long handle);

        void onChannelDisconnected(long handle);

        void onActionSucceeded(long handle, @JniType("std::string") String operation);

        void onActionFailed(long handle, @JniType("std::string") String operation, int reasonCode);
    }
}
