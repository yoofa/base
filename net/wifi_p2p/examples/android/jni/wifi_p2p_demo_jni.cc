/*
 * wifi_p2p_demo_jni.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include <jni.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "base/android/jni/jni_string.h"
#include "base/android/jni/jvm.h"
#include "base/errors.h"
#include "base/net/wifi_p2p/wifi_p2p_manager.h"
#include "third_party/jni_zero/jni_zero.h"

namespace ave {
namespace jni {

namespace {

using ave::base::net::wifi_p2p::WifiP2pConfig;
using ave::base::net::wifi_p2p::WifiP2pConnectConfig;
using ave::base::net::wifi_p2p::WifiP2pConnection;
using ave::base::net::wifi_p2p::WifiP2pConnectionRequest;
using ave::base::net::wifi_p2p::WifiP2pGroup;
using ave::base::net::wifi_p2p::WifiP2pGroupRoleToString;
using ave::base::net::wifi_p2p::WifiP2pLocalDevice;
using ave::base::net::wifi_p2p::WifiP2pManager;
using ave::base::net::wifi_p2p::WifiP2pObserver;
using ave::base::net::wifi_p2p::WifiP2pPeer;
using ave::base::net::wifi_p2p::WifiP2pWpsMethod;

std::string BytesToHexLocal(const std::vector<uint8_t>& bytes) {
  static constexpr std::string_view kHex = "0123456789abcdef";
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

}  // namespace

class DemoNativeSession final : public WifiP2pObserver {
 public:
  DemoNativeSession(JNIEnv* env, const jni_zero::JavaRef<jobject>& j_controller)
      : j_controller_(env, j_controller) {
    WifiP2pConfig cfg;
    manager_ = WifiP2pManager::Create(cfg);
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

  void Destroy(JNIEnv* /*env*/) { delete this; }

  std::string Initialize(JNIEnv* /*env*/) {
    return manager_ ? StatusToString(manager_->Initialize()) : "NO_INIT";
  }

  void Shutdown(JNIEnv* /*env*/) {
    if (manager_) {
      manager_->Shutdown();
    }
  }

  std::string SetDeviceName(JNIEnv* /*env*/, const std::string& name) {
    return manager_ ? StatusToString(manager_->SetDeviceName(name)) : "NO_INIT";
  }

  std::string SetWfdHex(JNIEnv* /*env*/, const std::string& hex) {
    if (!manager_) {
      return "NO_INIT";
    }
    std::vector<uint8_t> bytes;
    if (!HexToBytesLocal(hex, &bytes)) {
      return StatusToString(BAD_VALUE);
    }
    return StatusToString(manager_->SetWfdSubelements(bytes));
  }

  std::string StartDiscovery(JNIEnv* /*env*/) {
    return manager_ ? StatusToString(manager_->StartDiscovery()) : "NO_INIT";
  }

  std::string StopDiscovery(JNIEnv* /*env*/) {
    return manager_ ? StatusToString(manager_->StopDiscovery()) : "NO_INIT";
  }

  std::string StartListen(JNIEnv* /*env*/) {
    return manager_ ? StatusToString(manager_->StartListen()) : "NO_INIT";
  }

  std::string StopListen(JNIEnv* /*env*/) {
    return manager_ ? StatusToString(manager_->StopListen()) : "NO_INIT";
  }

  std::string ConnectPeer(JNIEnv* /*env*/, const std::string& peer_addr) {
    if (!manager_) {
      return "NO_INIT";
    }
    WifiP2pConnectConfig cfg;
    cfg.peer_address = peer_addr;
    cfg.wps_method = WifiP2pWpsMethod::kPbc;
    return StatusToString(manager_->Connect(cfg));
  }

  std::string CancelConnect(JNIEnv* /*env*/) {
    return manager_ ? StatusToString(manager_->CancelConnect()) : "NO_INIT";
  }

  std::string Disconnect(JNIEnv* /*env*/) {
    return manager_ ? StatusToString(manager_->Disconnect()) : "NO_INIT";
  }

  // WifiP2pObserver implementation (defined below after generated JNI header).
  void OnPeersChanged(const std::vector<WifiP2pPeer>& peers) override;
  void OnConnectionRequested(const WifiP2pConnectionRequest& request) override;
  void OnGroupStarted(const WifiP2pGroup& group) override;
  void OnConnectionReady(const WifiP2pConnection& connection) override;
  void OnDisconnected() override;
  void OnError(status_t error) override;
  void OnDiscoveryStateChanged(bool discovering) override;
  void OnListenStateChanged(bool listening) override;
  void OnLocalDeviceChanged(const WifiP2pLocalDevice& device) override;

 private:
  jni_zero::ScopedJavaGlobalRef<jobject> j_controller_;
  std::unique_ptr<WifiP2pManager> manager_;
};

}  // namespace jni
}  // namespace ave

#include "jni_headers/base/net/wifi_p2p/examples/android/generated_wifi_p2p_demo_jni/WifiP2pDemoController_jni.h"

namespace ave {
namespace jni {

void DemoNativeSession::OnPeersChanged(const std::vector<WifiP2pPeer>& peers) {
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
  Java_WifiP2pDemoController_handlePeersChanged(env, j_controller_, addrs,
                                                names, wfds);
}

void DemoNativeSession::OnConnectionRequested(
    const WifiP2pConnectionRequest& request) {
  JNIEnv* env = AttachCurrentThreadIfNeeded();
  Java_WifiP2pDemoController_handleLogEvent(
      env, j_controller_,
      "Inbound connection request from " + request.peer_address);
}

void DemoNativeSession::OnGroupStarted(const WifiP2pGroup& group) {
  JNIEnv* env = AttachCurrentThreadIfNeeded();
  Java_WifiP2pDemoController_handleGroupStarted(
      env, j_controller_, group.interface_name,
      WifiP2pGroupRoleToString(group.role), group.group_owner_address);
}

void DemoNativeSession::OnConnectionReady(const WifiP2pConnection& connection) {
  JNIEnv* env = AttachCurrentThreadIfNeeded();
  Java_WifiP2pDemoController_handleConnectionReady(
      env, j_controller_, connection.group.interface_name,
      WifiP2pGroupRoleToString(connection.group.role),
      connection.peer_device_address, connection.local_ip, connection.peer_ip);
}

void DemoNativeSession::OnDisconnected() {
  JNIEnv* env = AttachCurrentThreadIfNeeded();
  Java_WifiP2pDemoController_handleDisconnected(env, j_controller_);
}

void DemoNativeSession::OnError(status_t error) {
  JNIEnv* env = AttachCurrentThreadIfNeeded();
  Java_WifiP2pDemoController_handleError(env, j_controller_, error,
                                         StatusToString(error));
}

void DemoNativeSession::OnDiscoveryStateChanged(bool discovering) {
  JNIEnv* env = AttachCurrentThreadIfNeeded();
  Java_WifiP2pDemoController_handleLogEvent(
      env, j_controller_,
      std::string("Discovery state: ") + (discovering ? "ACTIVE" : "STOPPED"));
}

void DemoNativeSession::OnListenStateChanged(bool listening) {
  JNIEnv* env = AttachCurrentThreadIfNeeded();
  Java_WifiP2pDemoController_handleLogEvent(
      env, j_controller_,
      std::string("Listen state: ") + (listening ? "ACTIVE" : "STOPPED"));
}

void DemoNativeSession::OnLocalDeviceChanged(const WifiP2pLocalDevice& device) {
  JNIEnv* env = AttachCurrentThreadIfNeeded();
  Java_WifiP2pDemoController_handleLocalDeviceChanged(
      env, j_controller_, device.device_name, device.device_address,
      BytesToHexLocal(device.wfd_subelements));
}

static jlong JNI_WifiP2pDemoController_Create(
    JNIEnv* env,
    const jni_zero::JavaRef<jobject>& caller) {
  auto* session = new DemoNativeSession(env, caller);
  return reinterpret_cast<jlong>(session);
}

}  // namespace jni
}  // namespace ave
