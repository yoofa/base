/*
 * wifi_p2p_jni.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_ANDROID_WIFI_P2P_JNI_H_
#define BASE_NET_WIFI_P2P_ANDROID_WIFI_P2P_JNI_H_

#include <jni.h>

#include <string>

#include "base/errors.h"
#include "base/net/wifi_p2p/wfd_subelements.h"
#include "third_party/jni_zero/java_refs.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

class AndroidWifiP2pManager;

jni_zero::ScopedJavaLocalRef<jobject> JniWifiP2pBridgeCreate(
    JNIEnv* env,
    AndroidWifiP2pManager* owner);
status_t JniWifiP2pBridgeStart(JNIEnv* env,
                               const jni_zero::JavaRef<jobject>& obj);
void JniWifiP2pBridgeStop(JNIEnv* env, const jni_zero::JavaRef<jobject>& obj);
status_t JniWifiP2pBridgeSetDeviceName(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj,
                                       const std::string& name);
status_t JniWifiP2pBridgeSetWfdInfo(JNIEnv* env,
                                    const jni_zero::JavaRef<jobject>& obj,
                                    const AndroidWfdParams& params);
status_t JniWifiP2pBridgeDiscoverPeers(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj);
status_t JniWifiP2pBridgeStopPeerDiscovery(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& obj);
status_t JniWifiP2pBridgeStartListening(JNIEnv* env,
                                        const jni_zero::JavaRef<jobject>& obj);
status_t JniWifiP2pBridgeStopListening(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj);
status_t JniWifiP2pBridgeConnect(JNIEnv* env,
                                 const jni_zero::JavaRef<jobject>& obj,
                                 const std::string& peer_address,
                                 int wps_method,
                                 const std::string& pin,
                                 int group_owner_intent);
status_t JniWifiP2pBridgeCancelConnect(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj);
status_t JniWifiP2pBridgeRemoveGroup(JNIEnv* env,
                                     const jni_zero::JavaRef<jobject>& obj);
void JniWifiP2pBridgeRefreshConnectionState(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& obj);
bool JniWifiP2pBridgeCanResolveGoClientIp(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& obj);

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_ANDROID_WIFI_P2P_JNI_H_
