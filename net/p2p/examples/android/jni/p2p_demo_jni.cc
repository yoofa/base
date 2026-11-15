/*
 * p2p_demo_jni.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include <jni.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "base/android/jni/jni_string.h"
#include "base/android/jni/jvm.h"
#include "base/errors.h"
#include "base/net/p2p/p2p_manager.h"
#include "jni_headers/base/net/p2p/examples/android/generated_p2p_demo_jni/P2PDemoController_jni.h"
#include "third_party/jni_zero/jni_zero.h"

namespace ave {
namespace jni {

namespace {

using ave::base::net::p2p::P2PConfig;
using ave::base::net::p2p::P2PConnectConfig;
using ave::base::net::p2p::P2PConnection;
using ave::base::net::p2p::P2PConnectionRequest;
using ave::base::net::p2p::P2PGroup;
using ave::base::net::p2p::P2PGroupRoleToString;
using ave::base::net::p2p::P2PLocalDevice;
using ave::base::net::p2p::P2PManager;
using ave::base::net::p2p::P2PObserver;
using ave::base::net::p2p::P2PPeer;
using ave::base::net::p2p::P2PWpsMethod;

std::string BytesToHexLocal(const std::vector<uint8_t>& bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    out.push_back(kHex[(b >> 4) & 0x0f]);
    out.push_back(kHex[b & 0x0f]);
  }
  return out;
}

bool HexToBytesLocal(const std::string& hex_in, std::vector<uint8_t>* out) {
  out->clear();
  if (hex_in.empty()) {
    return true;
  }
  std::string s = hex_in;
  if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    s = s.substr(2);
  }
  if (s.size() % 2 != 0) {
    return false;
  }
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
      return 10 + (c - 'A');
    }
    return -1;
  };
  for (size_t i = 0; i < s.size(); i += 2) {
    int hi = nib(s[i]);
    int lo = nib(s[i + 1]);
    if (hi < 0 || lo < 0) {
      return false;
    }
    out->push_back(static_cast<uint8_t>((hi << 4) | lo));
  }
  return true;
}

jni_zero::ScopedJavaLocalRef<jobjectArray> ToJavaStringArray(
    JNIEnv* env,
    const std::vector<std::string>& items) {
  auto str_cls = jni_zero::ScopedJavaLocalRef<jclass>::Adopt(
      env, env->FindClass("java/lang/String"));
  auto arr = jni_zero::ScopedJavaLocalRef<jobjectArray>::Adopt(
      env, env->NewObjectArray(static_cast<jsize>(items.size()), str_cls.obj(),
                               nullptr));
  for (size_t i = 0; i < items.size(); ++i) {
    auto j_item = jni_zero::ScopedJavaLocalRef<jstring>::Adopt(
        env, env->NewStringUTF(items[i].c_str()));
    env->SetObjectArrayElement(arr.obj(), static_cast<jsize>(i), j_item.obj());
  }
  return arr;
}

class DemoNativeSession final : public P2PObserver {
 public:
  DemoNativeSession(JNIEnv* env, const jni_zero::JavaRef<jobject>& j_controller)
      : j_controller_(env, j_controller) {
    P2PConfig cfg;
    manager_ = P2PManager::Create(cfg);
    if (manager_) {
      manager_->SetObserver(this);
    }
  }

  ~DemoNativeSession() override {
    if (manager_) {
      manager_->SetObserver(nullptr);
      manager_->Shutdown();
    }
  }

  P2PManager* manager() { return manager_.get(); }

  void OnPeersChanged(const std::vector<P2PPeer>& peers) override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    std::vector<std::string> addrs;
    std::vector<std::string> names;
    std::vector<std::string> wfds;
    addrs.reserve(peers.size());
    names.reserve(peers.size());
    wfds.reserve(peers.size());
    for (const auto& p : peers) {
      addrs.push_back(p.device_address);
      names.push_back(p.device_name);
      wfds.push_back(BytesToHexLocal(p.wfd_subelements));
    }
    auto j_addrs = ToJavaStringArray(env, addrs);
    auto j_names = ToJavaStringArray(env, names);
    auto j_wfds = ToJavaStringArray(env, wfds);
    Java_P2PDemoController_handlePeersChanged(env, j_controller_, j_addrs,
                                              j_names, j_wfds);
  }

  void OnConnectionRequested(const P2PConnectionRequest& request) override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    Java_P2PDemoController_handleLogEvent(
        env, j_controller_,
        "Inbound connection request from " + request.peer_address);
  }

  void OnGroupStarted(const P2PGroup& group) override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    Java_P2PDemoController_handleGroupStarted(
        env, j_controller_, group.interface_name,
        P2PGroupRoleToString(group.role), group.group_owner_address);
  }

  void OnConnectionReady(const P2PConnection& connection) override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    Java_P2PDemoController_handleConnectionReady(
        env, j_controller_, connection.group.interface_name,
        P2PGroupRoleToString(connection.group.role),
        connection.peer_device_address, connection.local_ip,
        connection.peer_ip);
  }

  void OnDisconnected() override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    Java_P2PDemoController_handleDisconnected(env, j_controller_);
  }

  void OnError(status_t error) override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    Java_P2PDemoController_handleError(env, j_controller_, error,
                                       StatusToString(error));
  }

  void OnDiscoveryStateChanged(bool discovering) override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    Java_P2PDemoController_handleLogEvent(
        env, j_controller_,
        std::string("Discovery state: ") +
            (discovering ? "ACTIVE" : "STOPPED"));
  }

  void OnListenStateChanged(bool listening) override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    Java_P2PDemoController_handleLogEvent(
        env, j_controller_,
        std::string("Listen state: ") + (listening ? "ACTIVE" : "STOPPED"));
  }

  void OnLocalDeviceChanged(const P2PLocalDevice& device) override {
    JNIEnv* env = AttachCurrentThreadIfNeeded();
    Java_P2PDemoController_handleLocalDeviceChanged(
        env, j_controller_, device.device_name, device.device_address,
        BytesToHexLocal(device.wfd_subelements));
  }

 private:
  jni_zero::ScopedJavaGlobalRef<jobject> j_controller_;
  std::unique_ptr<P2PManager> manager_;
};

}  // namespace

static jlong JNI_P2PDemoController_Create(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& caller) {
  auto* session = new DemoNativeSession(env, caller);
  return reinterpret_cast<jlong>(session);
}

static void JNI_P2PDemoController_Destroy(JNIEnv* /*env*/, jlong native_ptr) {
  delete reinterpret_cast<DemoNativeSession*>(native_ptr);
}

static std::string JNI_P2PDemoController_Initialize(JNIEnv* /*env*/,
                                                    jlong native_ptr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  return StatusToString(s->manager()->Initialize());
}

static void JNI_P2PDemoController_Shutdown(JNIEnv* /*env*/, jlong native_ptr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (s && s->manager()) {
    s->manager()->Shutdown();
  }
}

static std::string JNI_P2PDemoController_SetDeviceName(JNIEnv* /*env*/,
                                                       jlong native_ptr,
                                                       std::string& name) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  return StatusToString(s->manager()->SetDeviceName(name));
}

static std::string JNI_P2PDemoController_SetWfdHex(JNIEnv* /*env*/,
                                                   jlong native_ptr,
                                                   std::string& hex) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  std::vector<uint8_t> bytes;
  if (!HexToBytesLocal(hex, &bytes)) {
    return StatusToString(BAD_VALUE);
  }
  return StatusToString(s->manager()->SetWfdSubelements(bytes));
}

static std::string JNI_P2PDemoController_StartDiscovery(JNIEnv* /*env*/,
                                                        jlong native_ptr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  return StatusToString(s->manager()->StartDiscovery());
}

static std::string JNI_P2PDemoController_StopDiscovery(JNIEnv* /*env*/,
                                                       jlong native_ptr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  return StatusToString(s->manager()->StopDiscovery());
}

static std::string JNI_P2PDemoController_StartListen(JNIEnv* /*env*/,
                                                     jlong native_ptr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  return StatusToString(s->manager()->StartListen());
}

static std::string JNI_P2PDemoController_StopListen(JNIEnv* /*env*/,
                                                    jlong native_ptr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  return StatusToString(s->manager()->StopListen());
}

static std::string JNI_P2PDemoController_ConnectPeer(JNIEnv* /*env*/,
                                                     jlong native_ptr,
                                                     std::string& peer_addr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  P2PConnectConfig cfg;
  cfg.peer_address = peer_addr;
  cfg.wps_method = P2PWpsMethod::kPbc;
  return StatusToString(s->manager()->Connect(cfg));
}

static std::string JNI_P2PDemoController_CancelConnect(JNIEnv* /*env*/,
                                                       jlong native_ptr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  return StatusToString(s->manager()->CancelConnect());
}

static std::string JNI_P2PDemoController_Disconnect(JNIEnv* /*env*/,
                                                    jlong native_ptr) {
  auto* s = reinterpret_cast<DemoNativeSession*>(native_ptr);
  if (!s || !s->manager()) {
    return "NO_INIT";
  }
  return StatusToString(s->manager()->Disconnect());
}

}  // namespace jni
}  // namespace ave
