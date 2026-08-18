/* Copyright (C) 2026 youfa.song <vsyfar@gmail.com> */
package io.github.yoofa;

import org.jni_zero.NativeMethods;

/** JNI Zero ownership bridge kept separate from MdnsManager's Java-call API. */
final class MdnsManagerBridge {
    private MdnsManagerBridge() {}

    static long createForJava(MdnsManager manager) {
        return MdnsManagerBridgeJni.get().createForJava(manager);
    }

    static void destroy(long pointer) {
        MdnsManagerBridgeJni.get().destroy(pointer);
    }

    static void onRegistrationResult(
            long pointer,
            long operationId,
            MdnsServiceInfo service,
            int error,
            boolean unregistered) {
        MdnsManagerBridgeJni.get()
                .onRegistrationResult(pointer, operationId, service, error, unregistered);
    }

    @NativeMethods
    interface Natives {
        long createForJava(MdnsManager manager);

        void destroy(long pointer);

        void onRegistrationResult(
                long pointer,
                long operationId,
                MdnsServiceInfo service,
                int error,
                boolean unregistered);
    }
}
