// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#ifndef BASE_NET_MDNS_MDNS_MANAGER_PLATFORM_H_
#define BASE_NET_MDNS_MDNS_MANAGER_PLATFORM_H_

#include <memory>

#if defined(__ANDROID__)
#include <jni.h>
#include "third_party/jni_zero/jni_zero.h"
#endif

#include "base/net/mdns/mdns_manager.h"

namespace ave::base::net::mdns {

std::unique_ptr<MdnsManager> CreatePlatformMdnsManager(
    MdnsManagerConfig config);

#if defined(__ANDROID__)
// Creates the Android implementation around a Java MdnsManager supplied by a
// Java caller. The native instance keeps a global reference to that object.
std::unique_ptr<MdnsManager> CreateAndroidMdnsManagerFromJava(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& java_manager);

void OnAndroidMdnsRegistrationResult(MdnsManager* manager,
                                     uint64_t operation_id,
                                     int32_t error_code,
                                     bool unregistered);
#endif

}  // namespace ave::base::net::mdns

#endif  // BASE_NET_MDNS_MDNS_MANAGER_PLATFORM_H_
