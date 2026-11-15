/*
 * p2p_jni.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_P2P_ANDROID_P2P_JNI_H_
#define BASE_NET_P2P_ANDROID_P2P_JNI_H_

#include <jni.h>

#include <string>

#include "base/errors.h"
#include "base/net/p2p/wfd_subelements.h"
#include "third_party/jni_zero/java_refs.h"

namespace ave {
namespace base {
namespace net {
namespace p2p {

class AndroidP2PManager;

jni_zero::ScopedJavaLocalRef<jobject> JniP2PBridgeCreate(
    JNIEnv* env,
    AndroidP2PManager* owner);
status_t JniP2PBridgeStart(JNIEnv* env, const jni_zero::JavaRef<jobject>& obj);
void JniP2PBridgeStop(JNIEnv* env, const jni_zero::JavaRef<jobject>& obj);
status_t JniP2PBridgeSetDeviceName(JNIEnv* env,
                                   const jni_zero::JavaRef<jobject>& obj,
                                   const std::string& name);
status_t JniP2PBridgeSetWfdInfo(JNIEnv* env,
                                const jni_zero::JavaRef<jobject>& obj,
                                const AndroidWfdParams& params);
status_t JniP2PBridgeDiscoverPeers(JNIEnv* env,
                                   const jni_zero::JavaRef<jobject>& obj);
status_t JniP2PBridgeStopPeerDiscovery(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj);
status_t JniP2PBridgeStartListening(JNIEnv* env,
                                    const jni_zero::JavaRef<jobject>& obj);
status_t JniP2PBridgeStopListening(JNIEnv* env,
                                   const jni_zero::JavaRef<jobject>& obj);
status_t JniP2PBridgeConnect(JNIEnv* env,
                             const jni_zero::JavaRef<jobject>& obj,
                             const std::string& peer_address,
                             int wps_method,
                             const std::string& pin,
                             int group_owner_intent);
status_t JniP2PBridgeCancelConnect(JNIEnv* env,
                                   const jni_zero::JavaRef<jobject>& obj);
status_t JniP2PBridgeRemoveGroup(JNIEnv* env,
                                 const jni_zero::JavaRef<jobject>& obj);
void JniP2PBridgeRefreshConnectionState(JNIEnv* env,
                                        const jni_zero::JavaRef<jobject>& obj);
bool JniP2PBridgeCanResolveGoClientIp(JNIEnv* env,
                                      const jni_zero::JavaRef<jobject>& obj);

}  // namespace p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_P2P_ANDROID_P2P_JNI_H_
