// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#include <jni.h>

#include "base/net/mdns/mdns_manager_platform.h"
#include "jni_headers/base/android/generated_base_jni/MdnsManagerBridge_jni.h"

namespace ave::jni {

static jlong JNI_MdnsManagerBridge_CreateForJava(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& java_manager) {
  auto manager =
      ave::base::net::mdns::CreateAndroidMdnsManagerFromJava(env, java_manager);
  return reinterpret_cast<jlong>(manager.release());
}

static void JNI_MdnsManagerBridge_Destroy(JNIEnv* /*env*/,
                                          jlong native_mdns_manager) {
  delete reinterpret_cast<ave::base::net::mdns::MdnsManager*>(
      native_mdns_manager);
}

static void JNI_MdnsManagerBridge_OnRegistrationResult(
    JNIEnv* /*env*/,
    jlong pointer,
    jlong operation_id,
    const jni_zero::JavaRef<jobject>& /*service*/,
    jint error,
    jboolean unregistered) {
  auto* manager = reinterpret_cast<ave::base::net::mdns::MdnsManager*>(pointer);
  ave::base::net::mdns::OnAndroidMdnsRegistrationResult(
      manager, static_cast<uint64_t>(operation_id), static_cast<int32_t>(error),
      unregistered != JNI_FALSE);
}

}  // namespace ave::jni
