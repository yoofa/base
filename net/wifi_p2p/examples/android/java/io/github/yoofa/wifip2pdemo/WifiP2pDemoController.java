/*
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

package io.github.yoofa.wifip2pdemo;

import android.content.Context;

import io.github.yoofa.ContextUtils;

import org.jni_zero.CalledByNative;
import org.jni_zero.JniType;
import org.jni_zero.NativeMethods;

/**
 * JNI wrapper used exclusively by the Android P2P Demo Activity to drive the public C++ {@code
 * ave::base::net::wifi_p2p::WifiP2pManager} interface.
 */
public final class WifiP2pDemoController {
    static {
        System.loadLibrary("wifi_p2p_demo_android");
    }

    public interface UiListener {
        void onPeersChanged(String[] addresses, String[] names, String[] wfdHexList);

        void onGroupStarted(String interfaceName, String role, String groupOwnerAddr);

        void onConnectionReady(
                String interfaceName,
                String role,
                String peerDeviceAddr,
                String localIp,
                String peerIp);

        void onDisconnected();

        void onError(int errorCode, String errorText);

        void onLocalDeviceChanged(String deviceName, String deviceAddress, String wfdHex);

        void onLogEvent(String message);
    }

    private final UiListener listener;
    private long nativePtr;

    public WifiP2pDemoController(Context context, UiListener listener) {
        ContextUtils.initialize(context.getApplicationContext());
        this.listener = listener;
        this.nativePtr = WifiP2pDemoControllerJni.get().create(this);
    }

    public void destroy() {
        if (nativePtr != 0) {
            WifiP2pDemoControllerJni.get().destroy(nativePtr);
            nativePtr = 0;
        }
    }

    public String initialize() {
        return nativePtr != 0 ? WifiP2pDemoControllerJni.get().initialize(nativePtr) : "NO_INIT";
    }

    public void shutdown() {
        if (nativePtr != 0) {
            WifiP2pDemoControllerJni.get().shutdown(nativePtr);
        }
    }

    public String setDeviceName(String name) {
        return nativePtr != 0
                ? WifiP2pDemoControllerJni.get().setDeviceName(nativePtr, name)
                : "NO_INIT";
    }

    public String setWfdHex(String hex) {
        return nativePtr != 0
                ? WifiP2pDemoControllerJni.get().setWfdHex(nativePtr, hex)
                : "NO_INIT";
    }

    public String startDiscovery() {
        return nativePtr != 0
                ? WifiP2pDemoControllerJni.get().startDiscovery(nativePtr)
                : "NO_INIT";
    }

    public String stopDiscovery() {
        return nativePtr != 0 ? WifiP2pDemoControllerJni.get().stopDiscovery(nativePtr) : "NO_INIT";
    }

    public String startListen() {
        return nativePtr != 0 ? WifiP2pDemoControllerJni.get().startListen(nativePtr) : "NO_INIT";
    }

    public String stopListen() {
        return nativePtr != 0 ? WifiP2pDemoControllerJni.get().stopListen(nativePtr) : "NO_INIT";
    }

    public String connectPeer(String peerAddress) {
        return nativePtr != 0
                ? WifiP2pDemoControllerJni.get().connectPeer(nativePtr, peerAddress)
                : "NO_INIT";
    }

    public String cancelConnect() {
        return nativePtr != 0 ? WifiP2pDemoControllerJni.get().cancelConnect(nativePtr) : "NO_INIT";
    }

    public String disconnect() {
        return nativePtr != 0 ? WifiP2pDemoControllerJni.get().disconnect(nativePtr) : "NO_INIT";
    }

    @CalledByNative
    void handlePeersChanged(
            @JniType("std::vector<std::string>") String[] addresses,
            @JniType("std::vector<std::string>") String[] names,
            @JniType("std::vector<std::string>") String[] wfdHexList) {
        listener.onPeersChanged(addresses, names, wfdHexList);
    }

    @CalledByNative
    void handleGroupStarted(
            @JniType("std::string") String interfaceName,
            @JniType("std::string") String role,
            @JniType("std::string") String groupOwnerAddr) {
        listener.onGroupStarted(interfaceName, role, groupOwnerAddr);
    }

    @CalledByNative
    void handleConnectionReady(
            @JniType("std::string") String interfaceName,
            @JniType("std::string") String role,
            @JniType("std::string") String peerDeviceAddr,
            @JniType("std::string") String localIp,
            @JniType("std::string") String peerIp) {
        listener.onConnectionReady(interfaceName, role, peerDeviceAddr, localIp, peerIp);
    }

    @CalledByNative
    void handleDisconnected() {
        listener.onDisconnected();
    }

    @CalledByNative
    void handleError(int errorCode, @JniType("std::string") String errorText) {
        listener.onError(errorCode, errorText);
    }

    @CalledByNative
    void handleLocalDeviceChanged(
            @JniType("std::string") String deviceName,
            @JniType("std::string") String deviceAddress,
            @JniType("std::string") String wfdHex) {
        listener.onLocalDeviceChanged(deviceName, deviceAddress, wfdHex);
    }

    @CalledByNative
    void handleLogEvent(@JniType("std::string") String message) {
        listener.onLogEvent(message);
    }

    @NativeMethods
    interface Natives {
        long create(WifiP2pDemoController caller);

        void destroy(long nativeDemoNativeSession);

        @JniType("std::string")
        String initialize(long nativeDemoNativeSession);

        void shutdown(long nativeDemoNativeSession);

        @JniType("std::string")
        String setDeviceName(long nativeDemoNativeSession, @JniType("std::string") String name);

        @JniType("std::string")
        String setWfdHex(long nativeDemoNativeSession, @JniType("std::string") String hex);

        @JniType("std::string")
        String startDiscovery(long nativeDemoNativeSession);

        @JniType("std::string")
        String stopDiscovery(long nativeDemoNativeSession);

        @JniType("std::string")
        String startListen(long nativeDemoNativeSession);

        @JniType("std::string")
        String stopListen(long nativeDemoNativeSession);

        @JniType("std::string")
        String connectPeer(
                long nativeDemoNativeSession, @JniType("std::string") String peerAddress);

        @JniType("std::string")
        String cancelConnect(long nativeDemoNativeSession);

        @JniType("std::string")
        String disconnect(long nativeDemoNativeSession);
    }
}
