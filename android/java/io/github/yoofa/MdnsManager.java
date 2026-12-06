/*
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 */

package io.github.yoofa;

import android.content.Context;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import android.util.Log;

import org.jni_zero.CalledByNative;
import org.jni_zero.JniType;

import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Android DNS-SD manager backed by {@link NsdManager}.
 *
 * <p>The object can originate in Java via {@link #create(Context)} or in C++ via the JNI Zero
 * generated {@code createForNative()} factory. The latter uses the application context installed
 * through {@link ContextUtils}.
 */
public final class MdnsManager implements AutoCloseable {
    public interface RegistrationListener {
        void onRegistered(MdnsServiceInfo service);

        void onRegistrationFailed(MdnsServiceInfo service, int error);

        void onUnregistered(MdnsServiceInfo service);

        void onUnregistrationFailed(MdnsServiceInfo service, int error);
    }

    public interface DiscoveryListener {
        void onStarted(String serviceType);

        void onStartFailed(String serviceType, int error);

        void onServiceFound(MdnsServiceInfo service);

        void onServiceLost(MdnsServiceInfo service);

        void onStopped(String serviceType);

        void onStopFailed(String serviceType, int error);
    }

    public interface ResolveListener {
        void onResolved(MdnsServiceInfo service);

        void onFailed(MdnsServiceInfo service, int error);
    }

    private static final String TAG = "MdnsManager";

    private static final class RegistrationHandle {
        final String serviceType;
        final String serviceName;
        NsdManager.RegistrationListener listener;
        boolean registered;
        boolean unregisterRequested;
        boolean unregisterSent;

        RegistrationHandle(String serviceType, String serviceName) {
            this.serviceType = serviceType;
            this.serviceName = serviceName;
        }
    }

    private final NsdManager nsdManager;
    // Native-originated operations are retained here because NsdManager stops
    // operations by listener identity rather than by a numeric handle.
    private final Map<Long, RegistrationHandle> nativeRegistrations = new ConcurrentHashMap<>();
    private long nativeMdnsManager;

    private MdnsManager(Context context) {
        nsdManager =
                (NsdManager) context.getApplicationContext().getSystemService(Context.NSD_SERVICE);
    }

    /** Creates a manager for Java callers and its paired native manager. */
    public static MdnsManager create(Context context) {
        if (context == null) throw new IllegalArgumentException("context is required");
        MdnsManager manager = new MdnsManager(context);
        manager.nativeMdnsManager = MdnsManagerBridge.createForJava(manager);
        return manager;
    }

    /** Returns the native peer for JNI clients that need to hand it to C++. */
    public long getNativeMdnsManager() {
        return nativeMdnsManager;
    }

    @Override
    public void close() {
        if (nativeMdnsManager != 0) {
            MdnsManagerBridge.destroy(nativeMdnsManager);
            nativeMdnsManager = 0;
        }
    }

    @CalledByNative
    private static MdnsManager createForNative() {
        Context context = ContextUtils.getApplicationContext();
        if (context == null) {
            throw new IllegalStateException("ContextUtils.initialize() must be called first");
        }
        return new MdnsManager(context);
    }

    @CalledByNative
    private void setNativeMdnsManager(long nativeMdnsManager) {
        if (this.nativeMdnsManager != 0) {
            throw new IllegalStateException("MdnsManager already has a native peer");
        }
        this.nativeMdnsManager = nativeMdnsManager;
    }

    public void registerService(MdnsServiceInfo service, RegistrationListener listener) {
        NsdServiceInfo nsdService = toNsdServiceInfo(service);
        nsdManager.registerService(
                nsdService,
                NsdManager.PROTOCOL_DNS_SD,
                new NsdManager.RegistrationListener() {
                    @Override
                    public void onServiceRegistered(NsdServiceInfo registered) {
                        listener.onRegistered(fromNsdServiceInfo(registered));
                    }

                    @Override
                    public void onRegistrationFailed(NsdServiceInfo failed, int errorCode) {
                        listener.onRegistrationFailed(fromNsdServiceInfo(failed), errorCode);
                    }

                    @Override
                    public void onServiceUnregistered(NsdServiceInfo unregistered) {
                        listener.onUnregistered(fromNsdServiceInfo(unregistered));
                    }

                    @Override
                    public void onUnregistrationFailed(NsdServiceInfo failed, int errorCode) {
                        listener.onUnregistrationFailed(fromNsdServiceInfo(failed), errorCode);
                    }
                });
    }

    @CalledByNative
    private void registerServiceFieldsFromNative(
            long operationId,
            @JniType("std::string") String serviceName,
            @JniType("std::string") String serviceType,
            int port,
            @JniType("std::vector<std::string>") String[] txtKeys,
            @JniType("std::vector<std::string>") String[] txtValues) {
        Map<String, byte[]> txt = new LinkedHashMap<>();
        int count = txtKeys != null ? txtKeys.length : 0;
        for (int i = 0; i < count; i++) {
            String key = txtKeys[i];
            if (key == null || key.isEmpty()) {
                continue;
            }
            String val =
                    (txtValues != null && i < txtValues.length && txtValues[i] != null)
                            ? txtValues[i]
                            : "";
            txt.put(key, val.getBytes(StandardCharsets.UTF_8));
        }
        MdnsServiceInfo info =
                new MdnsServiceInfo(serviceName, serviceType, "local.", "", null, port, txt);
        registerServiceFromNative(operationId, info);
    }

    @CalledByNative
    private void registerServiceFromNative(long operationId, MdnsServiceInfo service) {
        if (nsdManager == null) {
            MdnsManagerBridge.onRegistrationResult(
                    nativeMdnsManager, operationId, service, -1, false);
            return;
        }
        NsdServiceInfo nsdService = toNsdServiceInfo(service);
        RegistrationHandle handle =
                new RegistrationHandle(nsdService.getServiceType(), nsdService.getServiceName());
        NsdManager.RegistrationListener listener =
                new NsdManager.RegistrationListener() {
                    @Override
                    public void onServiceRegistered(NsdServiceInfo registered) {
                        boolean unregisterNow;
                        synchronized (handle) {
                            handle.registered = true;
                            unregisterNow = handle.unregisterRequested && !handle.unregisterSent;
                            if (unregisterNow) {
                                handle.unregisterSent = true;
                            }
                        }
                        Log.i(
                                TAG,
                                "onServiceRegistered: "
                                        + registered.getServiceName()
                                        + "."
                                        + registered.getServiceType()
                                        + (unregisterNow ? " (deferred unregister)" : ""));
                        if (unregisterNow) {
                            nativeRegistrations.remove(operationId, handle);
                            try {
                                nsdManager.unregisterService(this);
                            } catch (IllegalArgumentException e) {
                                Log.w(TAG, "Deferred unregisterService failed", e);
                            }
                            return;
                        }
                        MdnsManagerBridge.onRegistrationResult(
                                nativeMdnsManager,
                                operationId,
                                fromNsdServiceInfo(registered),
                                0,
                                false);
                    }

                    @Override
                    public void onRegistrationFailed(NsdServiceInfo failed, int error) {
                        Log.w(
                                TAG,
                                "onRegistrationFailed: "
                                        + failed.getServiceType()
                                        + " error="
                                        + error);
                        nativeRegistrations.remove(operationId, handle);
                        MdnsManagerBridge.onRegistrationResult(
                                nativeMdnsManager,
                                operationId,
                                fromNsdServiceInfo(failed),
                                error,
                                false);
                    }

                    @Override
                    public void onServiceUnregistered(NsdServiceInfo unregistered) {
                        Log.i(
                                TAG,
                                "onServiceUnregistered: "
                                        + unregistered.getServiceName()
                                        + "."
                                        + unregistered.getServiceType());
                        nativeRegistrations.remove(operationId, handle);
                        MdnsManagerBridge.onRegistrationResult(
                                nativeMdnsManager,
                                operationId,
                                fromNsdServiceInfo(unregistered),
                                0,
                                true);
                    }

                    @Override
                    public void onUnregistrationFailed(NsdServiceInfo failed, int error) {
                        Log.w(
                                TAG,
                                "onUnregistrationFailed: "
                                        + failed.getServiceType()
                                        + " error="
                                        + error);
                        nativeRegistrations.remove(operationId, handle);
                        MdnsManagerBridge.onRegistrationResult(
                                nativeMdnsManager,
                                operationId,
                                fromNsdServiceInfo(failed),
                                error,
                                true);
                    }
                };
        handle.listener = listener;
        nativeRegistrations.put(operationId, handle);
        try {
            Log.i(
                    TAG,
                    "registerService: "
                            + nsdService.getServiceName()
                            + "."
                            + nsdService.getServiceType()
                            + " port="
                            + nsdService.getPort());
            nsdManager.registerService(nsdService, NsdManager.PROTOCOL_DNS_SD, listener);
        } catch (IllegalArgumentException e) {
            nativeRegistrations.remove(operationId, handle);
            MdnsManagerBridge.onRegistrationResult(
                    nativeMdnsManager, operationId, service, -1, false);
        }
    }

    @CalledByNative
    private void unregisterServiceFromNative(long operationId) {
        RegistrationHandle handle = nativeRegistrations.get(operationId);
        if (handle == null || nsdManager == null) {
            return;
        }
        boolean unregisterNow;
        synchronized (handle) {
            handle.unregisterRequested = true;
            unregisterNow = handle.registered && !handle.unregisterSent;
            if (unregisterNow) {
                handle.unregisterSent = true;
            }
        }
        if (unregisterNow) {
            nativeRegistrations.remove(operationId, handle);
            try {
                Log.i(TAG, "unregisterService: " + handle.serviceName + "." + handle.serviceType);
                nsdManager.unregisterService(handle.listener);
            } catch (IllegalArgumentException e) {
                Log.w(TAG, "unregisterService ignored", e);
            }
        } else {
            Log.i(
                    TAG,
                    "unregisterService deferred until registered: "
                            + handle.serviceName
                            + "."
                            + handle.serviceType);
        }
    }

    public void discoverServices(String serviceType, DiscoveryListener listener) {
        nsdManager.discoverServices(
                serviceType,
                NsdManager.PROTOCOL_DNS_SD,
                new NsdManager.DiscoveryListener() {
                    @Override
                    public void onDiscoveryStarted(String type) {
                        listener.onStarted(type);
                    }

                    @Override
                    public void onStartDiscoveryFailed(String type, int error) {
                        listener.onStartFailed(type, error);
                    }

                    @Override
                    public void onServiceFound(NsdServiceInfo service) {
                        listener.onServiceFound(fromNsdServiceInfo(service));
                    }

                    @Override
                    public void onServiceLost(NsdServiceInfo service) {
                        listener.onServiceLost(fromNsdServiceInfo(service));
                    }

                    @Override
                    public void onDiscoveryStopped(String type) {
                        listener.onStopped(type);
                    }

                    @Override
                    public void onStopDiscoveryFailed(String type, int error) {
                        listener.onStopFailed(type, error);
                    }
                });
    }

    public void resolveService(MdnsServiceInfo service, ResolveListener listener) {
        nsdManager.resolveService(
                toNsdServiceInfo(service),
                new NsdManager.ResolveListener() {
                    @Override
                    public void onResolveFailed(NsdServiceInfo failed, int error) {
                        listener.onFailed(fromNsdServiceInfo(failed), error);
                    }

                    @Override
                    public void onServiceResolved(NsdServiceInfo resolved) {
                        listener.onResolved(fromNsdServiceInfo(resolved));
                    }
                });
    }

    private static NsdServiceInfo toNsdServiceInfo(MdnsServiceInfo service) {
        NsdServiceInfo result = new NsdServiceInfo();
        result.setServiceName(service.getServiceName());
        String type = service.getServiceType();
        if (type != null && type.endsWith(".")) {
            type = type.substring(0, type.length() - 1);
        }
        result.setServiceType(type);
        result.setPort(service.getPort());
        for (Map.Entry<String, byte[]> entry : service.getTxtRecords().entrySet()) {
            result.setAttribute(entry.getKey(), entry.getValue());
        }
        return result;
    }

    private static MdnsServiceInfo fromNsdServiceInfo(NsdServiceInfo service) {
        InetAddress host = service.getHost();
        String[] addresses = host == null ? new String[0] : new String[] {host.getHostAddress()};
        return new MdnsServiceInfo(
                service.getServiceName(),
                service.getServiceType(),
                "local.",
                host == null ? "" : host.getHostName(),
                addresses,
                service.getPort(),
                new LinkedHashMap<>(service.getAttributes()));
    }
}
