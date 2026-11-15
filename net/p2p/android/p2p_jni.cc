/*
 * p2p_jni.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/p2p/android/p2p_jni.h"

#include <jni.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "base/android/jni/jni_string.h"
#include "base/net/p2p/android/android_p2p_manager.h"
#include "base/net/p2p/p2p_types.h"
#include "jni_headers/base/net/p2p/generated_p2p_jni/P2PBridge_jni.h"
#include "third_party/jni_zero/jni_zero.h"

namespace ave {
namespace base {
namespace net {
namespace p2p {

jni_zero::ScopedJavaLocalRef<jobject> JniP2PBridgeCreate(
    JNIEnv* env,
    AndroidP2PManager* owner) {
  return ave::jni::Java_P2PBridge_create(env, reinterpret_cast<jlong>(owner));
}

status_t JniP2PBridgeStart(JNIEnv* env, const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(ave::jni::Java_P2PBridge_start(env, obj));
}

void JniP2PBridgeStop(JNIEnv* env, const jni_zero::JavaRef<jobject>& obj) {
  ave::jni::Java_P2PBridge_stop(env, obj);
}

status_t JniP2PBridgeSetDeviceName(JNIEnv* env,
                                   const jni_zero::JavaRef<jobject>& obj,
                                   const std::string& name) {
  return static_cast<status_t>(
      ave::jni::Java_P2PBridge_setDeviceName(env, obj, name));
}

status_t JniP2PBridgeSetWfdInfo(JNIEnv* env,
                                const jni_zero::JavaRef<jobject>& obj,
                                const AndroidWfdParams& params) {
  return static_cast<status_t>(ave::jni::Java_P2PBridge_setWfdInfo(
      env, obj, params.enabled, params.device_type, params.session_available,
      params.coupled_sink_at_source, params.coupled_sink_at_sink,
      params.content_protection, params.control_port, params.max_throughput,
      params.has_r2, params.r2_device_type));
}

status_t JniP2PBridgeDiscoverPeers(JNIEnv* env,
                                   const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_P2PBridge_discoverPeers(env, obj));
}

status_t JniP2PBridgeStopPeerDiscovery(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_P2PBridge_stopPeerDiscovery(env, obj));
}

status_t JniP2PBridgeStartListening(JNIEnv* env,
                                    const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_P2PBridge_startListening(env, obj));
}

status_t JniP2PBridgeStopListening(JNIEnv* env,
                                   const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_P2PBridge_stopListening(env, obj));
}

status_t JniP2PBridgeConnect(JNIEnv* env,
                             const jni_zero::JavaRef<jobject>& obj,
                             const std::string& peer_address,
                             int wps_method,
                             const std::string& pin,
                             int group_owner_intent) {
  return static_cast<status_t>(ave::jni::Java_P2PBridge_connect(
      env, obj, peer_address, wps_method, pin, group_owner_intent));
}

status_t JniP2PBridgeCancelConnect(JNIEnv* env,
                                   const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_P2PBridge_cancelConnect(env, obj));
}

status_t JniP2PBridgeRemoveGroup(JNIEnv* env,
                                 const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(ave::jni::Java_P2PBridge_removeGroup(env, obj));
}

void JniP2PBridgeRefreshConnectionState(JNIEnv* env,
                                        const jni_zero::JavaRef<jobject>& obj) {
  ave::jni::Java_P2PBridge_refreshConnectionState(env, obj);
}

bool JniP2PBridgeCanResolveGoClientIp(JNIEnv* env,
                                      const jni_zero::JavaRef<jobject>& obj) {
  return ave::jni::Java_P2PBridge_canResolveGoClientIp(env, obj) == JNI_TRUE;
}

}  // namespace p2p
}  // namespace net
}  // namespace base

namespace jni {

using ave::base::net::p2p::AndroidP2PManager;
using ave::base::net::p2p::BuildWfdSubelementsFromAndroid;
using ave::base::net::p2p::NormalizeMacAddress;
using ave::base::net::p2p::P2PPeer;

static void JNI_P2PBridge_OnP2pStateChanged(JNIEnv* /*env*/,
                                            jlong handle,
                                            jboolean enabled) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidP2PManager*>(handle);
  mgr->OnNativeP2pStateChanged(enabled == JNI_TRUE);
}

static void JNI_P2PBridge_OnLocalDeviceChanged(JNIEnv* /*env*/,
                                               jlong handle,
                                               std::string& device_name,
                                               std::string& device_address) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidP2PManager*>(handle);
  mgr->OnNativeLocalDeviceChanged(device_name, device_address);
}

static void JNI_P2PBridge_OnPeersUpdated(JNIEnv* /*env*/,
                                         jlong handle,
                                         std::vector<std::string>& addresses,
                                         std::vector<std::string>& names,
                                         std::vector<int32_t>& /*statuses*/,
                                         std::vector<bool>& group_owners,
                                         std::vector<bool>& wfd_enabled,
                                         std::vector<int32_t>& wfd_device_info,
                                         std::vector<int32_t>& wfd_ctrl_port,
                                         std::vector<int32_t>& wfd_max_tp,
                                         std::vector<bool>& wfd_has_r2,
                                         std::vector<int32_t>& wfd_r2_info) {
  if (handle == 0) {
    return;
  }

  const size_t count = addresses.size();
  std::vector<P2PPeer> peers;
  peers.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    std::string norm_addr;
    if (!NormalizeMacAddress(addresses[i], &norm_addr)) {
      continue;
    }
    P2PPeer peer;
    peer.device_address = std::move(norm_addr);
    if (i < names.size()) {
      peer.device_name = std::move(names[i]);
    }
    peer.group_capability =
        (i < group_owners.size() && group_owners[i]) ? 0x01 : 0x00;
    if (i < wfd_enabled.size() && wfd_enabled[i]) {
      uint16_t dev_info = (i < wfd_device_info.size())
                              ? static_cast<uint16_t>(wfd_device_info[i])
                              : 0;
      uint16_t ctrl_port = (i < wfd_ctrl_port.size())
                               ? static_cast<uint16_t>(wfd_ctrl_port[i])
                               : 0;
      uint16_t max_tp =
          (i < wfd_max_tp.size()) ? static_cast<uint16_t>(wfd_max_tp[i]) : 0;
      bool has_r2 = (i < wfd_has_r2.size()) && wfd_has_r2[i];
      uint16_t r2_info =
          (i < wfd_r2_info.size()) ? static_cast<uint16_t>(wfd_r2_info[i]) : 0;
      peer.wfd_subelements = BuildWfdSubelementsFromAndroid(
          dev_info, ctrl_port, max_tp, has_r2, r2_info);
    }
    peers.push_back(std::move(peer));
  }

  auto* mgr = reinterpret_cast<AndroidP2PManager*>(handle);
  mgr->OnNativePeersUpdated(std::move(peers));
}

static void JNI_P2PBridge_OnGroupAndConnectionUpdated(
    JNIEnv* /*env*/,
    jlong handle,
    jboolean is_group_owner,
    std::string& interface_name,
    std::string& ssid,
    jint frequency_mhz,
    std::string& local_interface_mac,
    std::string& group_owner_address,
    std::string& peer_device_address,
    std::string& local_ip,
    std::string& peer_ip,
    jint client_count) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidP2PManager*>(handle);
  mgr->OnNativeGroupAndConnectionUpdated(
      is_group_owner == JNI_TRUE, interface_name, ssid, frequency_mhz,
      local_interface_mac, group_owner_address, peer_device_address, local_ip,
      peer_ip, client_count);
}

static void JNI_P2PBridge_OnGroupRemoved(JNIEnv* /*env*/, jlong handle) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidP2PManager*>(handle);
  mgr->OnNativeGroupRemoved();
}

static void JNI_P2PBridge_OnChannelDisconnected(JNIEnv* /*env*/, jlong handle) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidP2PManager*>(handle);
  mgr->OnNativeChannelDisconnected();
}

static void JNI_P2PBridge_OnActionSucceeded(JNIEnv* /*env*/,
                                            jlong handle,
                                            std::string& operation) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidP2PManager*>(handle);
  mgr->OnNativeActionSucceeded(operation);
}

static void JNI_P2PBridge_OnActionFailed(JNIEnv* /*env*/,
                                         jlong handle,
                                         std::string& operation,
                                         jint reason_code) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidP2PManager*>(handle);
  mgr->OnNativeActionFailed(operation, reason_code);
}

}  // namespace jni
}  // namespace ave
