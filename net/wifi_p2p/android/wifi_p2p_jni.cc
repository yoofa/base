/*
 * wifi_p2p_jni.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/android/wifi_p2p_jni.h"

#include <jni.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "base/android/jni/jni_string.h"
#include "base/net/wifi_p2p/android/android_wifi_p2p_manager.h"
#include "base/net/wifi_p2p/wifi_p2p_types.h"
#include "jni_headers/base/net/wifi_p2p/generated_wifi_p2p_jni/WifiP2pBridge_jni.h"
#include "third_party/jni_zero/jni_zero.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

jni_zero::ScopedJavaLocalRef<jobject> JniWifiP2pBridgeCreate(
    JNIEnv* env,
    AndroidWifiP2pManager* owner) {
  return ave::jni::Java_WifiP2pBridge_create(env,
                                             reinterpret_cast<jlong>(owner));
}

status_t JniWifiP2pBridgeStart(JNIEnv* env,
                               const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(ave::jni::Java_WifiP2pBridge_start(env, obj));
}

void JniWifiP2pBridgeStop(JNIEnv* env, const jni_zero::JavaRef<jobject>& obj) {
  ave::jni::Java_WifiP2pBridge_stop(env, obj);
}

status_t JniWifiP2pBridgeSetDeviceName(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj,
                                       const std::string& name) {
  return static_cast<status_t>(
      ave::jni::Java_WifiP2pBridge_setDeviceName(env, obj, name));
}

status_t JniWifiP2pBridgeSetWfdInfo(JNIEnv* env,
                                    const jni_zero::JavaRef<jobject>& obj,
                                    const AndroidWfdParams& params) {
  return static_cast<status_t>(ave::jni::Java_WifiP2pBridge_setWfdInfo(
      env, obj, params.enabled, params.device_type, params.session_available,
      params.coupled_sink_at_source, params.coupled_sink_at_sink,
      params.content_protection, params.control_port, params.max_throughput,
      params.has_r2, params.r2_device_type));
}

status_t JniWifiP2pBridgeDiscoverPeers(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_WifiP2pBridge_discoverPeers(env, obj));
}

status_t JniWifiP2pBridgeStopPeerDiscovery(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_WifiP2pBridge_stopPeerDiscovery(env, obj));
}

status_t JniWifiP2pBridgeStartListening(JNIEnv* env,
                                        const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_WifiP2pBridge_startListening(env, obj));
}

status_t JniWifiP2pBridgeStopListening(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_WifiP2pBridge_stopListening(env, obj));
}

status_t JniWifiP2pBridgeConnect(JNIEnv* env,
                                 const jni_zero::JavaRef<jobject>& obj,
                                 const std::string& peer_address,
                                 int wps_method,
                                 const std::string& pin,
                                 int group_owner_intent) {
  return static_cast<status_t>(ave::jni::Java_WifiP2pBridge_connect(
      env, obj, peer_address, wps_method, pin, group_owner_intent));
}

status_t JniWifiP2pBridgeCancelConnect(JNIEnv* env,
                                       const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_WifiP2pBridge_cancelConnect(env, obj));
}

status_t JniWifiP2pBridgeRemoveGroup(JNIEnv* env,
                                     const jni_zero::JavaRef<jobject>& obj) {
  return static_cast<status_t>(
      ave::jni::Java_WifiP2pBridge_removeGroup(env, obj));
}

void JniWifiP2pBridgeRefreshConnectionState(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& obj) {
  ave::jni::Java_WifiP2pBridge_refreshConnectionState(env, obj);
}

bool JniWifiP2pBridgeCanResolveGoClientIp(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& obj) {
  return ave::jni::Java_WifiP2pBridge_canResolveGoClientIp(env, obj) ==
         JNI_TRUE;
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base

namespace jni {

using ave::base::net::wifi_p2p::AndroidWifiP2pManager;
using ave::base::net::wifi_p2p::BuildWfdSubelementsFromAndroid;
using ave::base::net::wifi_p2p::NormalizeMacAddress;
using ave::base::net::wifi_p2p::WifiP2pPeer;

static void JNI_WifiP2pBridge_OnP2pStateChanged(JNIEnv* /*env*/,
                                                jlong handle,
                                                jboolean enabled) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidWifiP2pManager*>(handle);
  mgr->OnNativeP2pStateChanged(enabled == JNI_TRUE);
}

static void JNI_WifiP2pBridge_OnLocalDeviceChanged(JNIEnv* /*env*/,
                                                   jlong handle,
                                                   std::string& deviceName,
                                                   std::string& deviceAddress) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidWifiP2pManager*>(handle);
  mgr->OnNativeLocalDeviceChanged(deviceName, deviceAddress);
}

static void JNI_WifiP2pBridge_OnPeersUpdated(
    JNIEnv* /*env*/,
    jlong handle,
    std::vector<std::string>& addresses,
    std::vector<std::string>& names,
    std::vector<int32_t>& /*statuses*/,
    std::vector<bool>& groupOwners,
    std::vector<bool>& wfdEnabled,
    std::vector<int32_t>& wfdDeviceInfo,
    std::vector<int32_t>& wfdCtrlPort,
    std::vector<int32_t>& wfdMaxThroughput,
    std::vector<bool>& wfdHasR2,
    std::vector<int32_t>& wfdR2DeviceInfo) {
  if (handle == 0) {
    return;
  }

  const size_t count = addresses.size();
  std::vector<WifiP2pPeer> peers;
  peers.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    std::string norm_addr;
    if (!NormalizeMacAddress(addresses[i], &norm_addr)) {
      continue;
    }
    WifiP2pPeer peer;
    peer.device_address = std::move(norm_addr);
    if (i < names.size()) {
      peer.device_name = std::move(names[i]);
    }
    peer.group_capability =
        (i < groupOwners.size() && groupOwners[i]) ? 0x01 : 0x00;
    if (i < wfdEnabled.size() && wfdEnabled[i]) {
      uint16_t dev_info = (i < wfdDeviceInfo.size())
                              ? static_cast<uint16_t>(wfdDeviceInfo[i])
                              : 0;
      uint16_t ctrl_port =
          (i < wfdCtrlPort.size()) ? static_cast<uint16_t>(wfdCtrlPort[i]) : 0;
      uint16_t max_tp = (i < wfdMaxThroughput.size())
                            ? static_cast<uint16_t>(wfdMaxThroughput[i])
                            : 0;
      bool has_r2 = (i < wfdHasR2.size()) && wfdHasR2[i];
      uint16_t r2_info = (i < wfdR2DeviceInfo.size())
                             ? static_cast<uint16_t>(wfdR2DeviceInfo[i])
                             : 0;
      peer.wfd_subelements = BuildWfdSubelementsFromAndroid(
          dev_info, ctrl_port, max_tp, has_r2, r2_info);
    }
    peers.push_back(std::move(peer));
  }

  auto* mgr = reinterpret_cast<AndroidWifiP2pManager*>(handle);
  mgr->OnNativePeersUpdated(std::move(peers));
}

static void JNI_WifiP2pBridge_OnGroupAndConnectionUpdated(
    JNIEnv* /*env*/,
    jlong handle,
    jboolean isGroupOwner,
    std::string& interfaceName,
    std::string& ssid,
    jint frequencyMhz,
    std::string& localInterfaceMac,
    std::string& groupOwnerAddress,
    std::string& peerDeviceAddress,
    std::string& localIp,
    std::string& peerIp,
    jint clientCount) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidWifiP2pManager*>(handle);
  mgr->OnNativeGroupAndConnectionUpdated(
      isGroupOwner == JNI_TRUE, interfaceName, ssid, frequencyMhz,
      localInterfaceMac, groupOwnerAddress, peerDeviceAddress, localIp, peerIp,
      clientCount);
}

static void JNI_WifiP2pBridge_OnGroupRemoved(JNIEnv* /*env*/, jlong handle) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidWifiP2pManager*>(handle);
  mgr->OnNativeGroupRemoved();
}

static void JNI_WifiP2pBridge_OnChannelDisconnected(JNIEnv* /*env*/,
                                                    jlong handle) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidWifiP2pManager*>(handle);
  mgr->OnNativeChannelDisconnected();
}

static void JNI_WifiP2pBridge_OnActionSucceeded(JNIEnv* /*env*/,
                                                jlong handle,
                                                std::string& operation) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidWifiP2pManager*>(handle);
  mgr->OnNativeActionSucceeded(operation);
}

static void JNI_WifiP2pBridge_OnActionFailed(JNIEnv* /*env*/,
                                             jlong handle,
                                             std::string& operation,
                                             jint reasonCode) {
  if (handle == 0) {
    return;
  }
  auto* mgr = reinterpret_cast<AndroidWifiP2pManager*>(handle);
  mgr->OnNativeActionFailed(operation, reasonCode);
}

}  // namespace jni
}  // namespace ave
