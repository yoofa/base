/*
 * android_wifi_p2p_manager.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/android/android_wifi_p2p_manager.h"

#include <utility>

#include "base/android/jni/jvm.h"
#include "base/logging.h"
#include "base/net/wifi_p2p/android/wifi_p2p_jni.h"
#include "base/net/wifi_p2p/wfd_subelements.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

namespace {

constexpr int64_t kAndroidGroupPollMs = 400;

// Android WifiP2pManager ActionListener failure constants:
// ERROR = 0, P2P_UNSUPPORTED = 1, BUSY = 2, NO_SERVICE_REQUESTS = 3
status_t MapWifiP2pFailureReason(int reason) {
  switch (reason) {
    case 1:  // WifiP2pManager.P2P_UNSUPPORTED
      return NOT_SUPPORTED;
    case 2:  // WifiP2pManager.BUSY
      return E_AGAIN;
    default:
      return FAILED_TRANSACTION;
  }
}

}  // namespace

AndroidWifiP2pManager::AndroidWifiP2pManager(const WifiP2pConfig& config)
    : config_(config), callback_gate_(std::make_shared<CallbackGate>()) {}

AndroidWifiP2pManager::~AndroidWifiP2pManager() {
  Shutdown();
}

status_t AndroidWifiP2pManager::Initialize() {
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ != WifiP2pState::kUninitialized) {
      return ALREADY_EXISTS;
    }
  }

  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  if (!env) {
    return NO_INIT;
  }

  auto bridge_local = JniWifiP2pBridgeCreate(env, this);
  if (!bridge_local.obj()) {
    AVE_LOG(LS_ERROR)
        << "WifiP2pBridge.create returned null (ContextUtils unset?)";
    return NO_INIT;
  }

  {
    std::lock_guard<std::mutex> cb_lock(callback_gate_->mutex);
    callback_gate_->active = true;
  }
  alive_token_ = std::make_shared<AliveToken>();

  if (config_.event_thread) {
    event_thread_ = config_.event_thread;
  } else {
    owned_event_thread_ = std::make_unique<SocketThread>();
    owned_event_thread_->Start();
    event_thread_ = owned_event_thread_.get();
  }

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    j_bridge_.Reset(env, bridge_local);
    can_resolve_go_client_ip_ =
        JniWifiP2pBridgeCanResolveGoClientIp(env, j_bridge_);
    ++lifecycle_epoch_;
    ++connection_generation_;
    ResetConnectionContextLocked();
    peers_.clear();
    discovering_ = false;
    listening_ = false;
    local_device_ = WifiP2pLocalDevice{};
    pending_device_name_.clear();
    pending_wfd_subelements_.clear();
    state_ = WifiP2pState::kIdle;
  }

  status_t st = JniWifiP2pBridgeStart(env, j_bridge_);
  if (st != OK) {
    AVE_LOG(LS_ERROR) << "WifiP2pBridge.start failed with status=" << st;
    Shutdown();
    return st;
  }

  return OK;
}

void AndroidWifiP2pManager::Shutdown() {
  {
    std::lock_guard<std::mutex> cb_lock(callback_gate_->mutex);
    callback_gate_->active = false;
  }
  if (alive_token_) {
    alive_token_->alive.store(false);
  }

  jni_zero::ScopedJavaGlobalRef<jobject> bridge_to_stop;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized && !j_bridge_.obj() &&
        !event_thread_) {
      return;
    }
    ++lifecycle_epoch_;
    ++connection_generation_;
    state_ = WifiP2pState::kUninitialized;
    discovering_ = false;
    listening_ = false;
    peers_.clear();
    ResetConnectionContextLocked();
    bridge_to_stop = std::move(j_bridge_);
  }

  if (bridge_to_stop.obj()) {
    JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
    if (env) {
      JniWifiP2pBridgeStop(env, bridge_to_stop);
    }
    bridge_to_stop.Reset();
  }

  if (owned_event_thread_) {
    if (!owned_event_thread_->IsCurrent()) {
      owned_event_thread_->Stop();
    }
    owned_event_thread_.reset();
  }
  event_thread_ = nullptr;

  if (config_.callback_runner && !config_.callback_runner->IsCurrent()) {
    config_.callback_runner->PostTaskAndWait([]() {});
  }
}

void AndroidWifiP2pManager::SetObserver(WifiP2pObserver* observer) {
  std::lock_guard<std::mutex> cb_lock(callback_gate_->mutex);
  callback_gate_->observer = observer;
}

void AndroidWifiP2pManager::PostToEventThread(std::function<void()> task) {
  auto token = alive_token_;
  SocketThread* loop = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !event_thread_) {
      return;
    }
    loop = event_thread_;
  }
  loop->PostTask([token, task = std::move(task)]() {
    if (token && token->alive.load()) {
      task();
    }
  });
}

void AndroidWifiP2pManager::NotifyObserver(
    std::function<void(WifiP2pObserver*)> fn) {
  auto gate = callback_gate_;
  auto token = alive_token_;
  if (!gate || !token || !token->alive.load()) {
    return;
  }

  auto dispatch = [gate, token, fn = std::move(fn)]() {
    if (!token->alive.load()) {
      return;
    }
    std::lock_guard<std::mutex> lock(gate->mutex);
    if (!gate->active || !gate->observer) {
      return;
    }
    fn(gate->observer);
  };

  if (config_.callback_runner) {
    config_.callback_runner->PostTask(std::move(dispatch));
  } else {
    dispatch();
  }
}

status_t AndroidWifiP2pManager::SetDeviceName(const std::string& name) {
  if (name.empty() || name.size() > 32) {
    return BAD_VALUE;
  }
  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    pending_device_name_ = name;
    bridge = j_bridge_;
  }
  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  return JniWifiP2pBridgeSetDeviceName(env, bridge, name);
}

status_t AndroidWifiP2pManager::SetWfdSubelements(
    const std::vector<uint8_t>& data) {
  AndroidWfdParams params;
  status_t conv_st = ConvertWfdSubelementsToAndroid(data, &params);
  if (conv_st != OK) {
    return conv_st;
  }

  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    pending_wfd_subelements_ = data;
    bridge = j_bridge_;
  }

  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  return JniWifiP2pBridgeSetWfdInfo(env, bridge, params);
}

std::vector<uint8_t> AndroidWifiP2pManager::GetWfdSubelements() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return local_device_.wfd_subelements;
}

status_t AndroidWifiP2pManager::StartDiscovery() {
  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    bridge = j_bridge_;
  }
  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  return JniWifiP2pBridgeDiscoverPeers(env, bridge);
}

status_t AndroidWifiP2pManager::StopDiscovery() {
  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    bridge = j_bridge_;
  }
  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  return JniWifiP2pBridgeStopPeerDiscovery(env, bridge);
}

status_t AndroidWifiP2pManager::StartListen() {
  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    bridge = j_bridge_;
  }
  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  return JniWifiP2pBridgeStartListening(env, bridge);
}

status_t AndroidWifiP2pManager::StopListen() {
  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    bridge = j_bridge_;
  }
  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  return JniWifiP2pBridgeStopListening(env, bridge);
}

status_t AndroidWifiP2pManager::Connect(const WifiP2pConnectConfig& config) {
  std::string norm_mac;
  if (!NormalizeMacAddress(config.peer_address, &norm_mac)) {
    return BAD_VALUE;
  }
  if (config.group_owner_intent < -1 || config.group_owner_intent > 15) {
    return BAD_VALUE;
  }
  if (config.wps_method == WifiP2pWpsMethod::kKeypad && config.pin.empty()) {
    return BAD_VALUE;
  }

  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  uint64_t gen = 0;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    if (state_ != WifiP2pState::kIdle) {
      return ALREADY_EXISTS;
    }
    state_ = WifiP2pState::kConnecting;
    gen = ++connection_generation_;
    ResetConnectionContextLocked();
    target_peer_dev_addr_ = norm_mac;
    bridge = j_bridge_;
  }

  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  status_t st = JniWifiP2pBridgeConnect(env, bridge, norm_mac,
                                        static_cast<int>(config.wps_method),
                                        config.pin, config.group_owner_intent);
  if (st != OK) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (connection_generation_ == gen && state_ == WifiP2pState::kConnecting) {
      ++connection_generation_;
      ResetConnectionContextLocked();
      state_ = WifiP2pState::kIdle;
    }
    return st;
  }

  PostToEventThread([this, gen]() { StartConnectTimerOnLoop(gen); });
  return OK;
}

status_t AndroidWifiP2pManager::AcceptConnection(
    const std::string& peer_address,
    const std::string& /*pin*/) {
  std::string norm_mac;
  if (!NormalizeMacAddress(peer_address, &norm_mac)) {
    return BAD_VALUE;
  }
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (state_ == WifiP2pState::kUninitialized) {
    return NO_INIT;
  }
  // Inbound P2P connection authorization on standard Android apps is handled
  // via the system confirmation dialog.
  return NOT_SUPPORTED;
}

status_t AndroidWifiP2pManager::CancelConnect() {
  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    if (state_ != WifiP2pState::kConnecting) {
      return INVALID_OPERATION;
    }
    state_ = WifiP2pState::kDisconnecting;
    ++connection_generation_;
    bridge = j_bridge_;
  }

  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  status_t st = JniWifiP2pBridgeCancelConnect(env, bridge);
  if (st != OK) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kDisconnecting) {
      ResetConnectionContextLocked();
      state_ = WifiP2pState::kIdle;
    }
  }
  return st;
}

status_t AndroidWifiP2pManager::Disconnect() {
  jni_zero::ScopedJavaGlobalRef<jobject> bridge;
  bool delegate_cancel = false;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized || !j_bridge_.obj()) {
      return NO_INIT;
    }
    if (state_ == WifiP2pState::kConnecting) {
      delegate_cancel = true;
    } else if (state_ != WifiP2pState::kGroupFormed &&
               state_ != WifiP2pState::kConnected) {
      return INVALID_OPERATION;
    } else {
      state_ = WifiP2pState::kDisconnecting;
      ++connection_generation_;
      bridge = j_bridge_;
    }
  }
  if (delegate_cancel) {
    return CancelConnect();
  }

  JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
  return JniWifiP2pBridgeRemoveGroup(env, bridge);
}

std::vector<WifiP2pPeer> AndroidWifiP2pManager::GetPeers() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  std::vector<WifiP2pPeer> out;
  out.reserve(peers_.size());
  for (const auto& [addr, peer] : peers_) {
    out.push_back(peer);
  }
  return out;
}

WifiP2pLocalDevice AndroidWifiP2pManager::GetLocalDevice() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return local_device_;
}

WifiP2pState AndroidWifiP2pManager::GetState() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return state_;
}

bool AndroidWifiP2pManager::IsDiscovering() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return discovering_;
}

bool AndroidWifiP2pManager::IsListening() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return listening_;
}

std::optional<WifiP2pGroup> AndroidWifiP2pManager::GetCurrentGroup() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return current_group_;
}

std::optional<WifiP2pConnection> AndroidWifiP2pManager::GetCurrentConnection()
    const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return current_connection_;
}

void AndroidWifiP2pManager::ResetConnectionContextLocked() {
  target_peer_dev_addr_.clear();
  current_group_.reset();
  current_connection_.reset();
  reported_go_ip_unsupported_ = false;
}

void AndroidWifiP2pManager::OnNativeP2pStateChanged(bool enabled) {
  PostToEventThread([this, enabled]() {
    bool lost_active = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      p2p_enabled_ = enabled;
      if (!enabled) {
        discovering_ = false;
        listening_ = false;
        peers_.clear();
        if (state_ == WifiP2pState::kConnecting ||
            state_ == WifiP2pState::kGroupFormed ||
            state_ == WifiP2pState::kConnected ||
            state_ == WifiP2pState::kDisconnecting) {
          ++connection_generation_;
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
          lost_active = true;
        }
      }
    }
    if (!enabled) {
      NotifyObserver([](WifiP2pObserver* obs) { obs->OnPeersChanged({}); });
      if (lost_active) {
        NotifyObserver([](WifiP2pObserver* obs) { obs->OnDisconnected(); });
      }
    }
  });
}

void AndroidWifiP2pManager::OnNativeLocalDeviceChanged(std::string name,
                                                       std::string address) {
  PostToEventThread(
      [this, name = std::move(name), address = std::move(address)]() {
        WifiP2pLocalDevice snapshot;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          if (state_ == WifiP2pState::kUninitialized) {
            return;
          }
          if (!name.empty()) {
            local_device_.device_name = name;
          }
          std::string norm_mac;
          if (NormalizeMacAddress(address, &norm_mac) &&
              norm_mac != "02:00:00:00:00:00") {
            local_device_.device_address = norm_mac;
          } else if (local_device_.device_address.empty() && !address.empty()) {
            local_device_.device_address = address;
          }
          snapshot = local_device_;
        }
        NotifyObserver([snapshot](WifiP2pObserver* obs) {
          obs->OnLocalDeviceChanged(snapshot);
        });
      });
}

void AndroidWifiP2pManager::OnNativePeersUpdated(
    std::vector<WifiP2pPeer> peers) {
  PostToEventThread([this, peers = std::move(peers)]() {
    std::vector<WifiP2pPeer> snapshot;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (state_ == WifiP2pState::kUninitialized) {
        return;
      }
      peers_.clear();
      for (const auto& p : peers) {
        if (!p.device_address.empty()) {
          peers_[p.device_address] = p;
        }
      }
      snapshot.reserve(peers_.size());
      for (const auto& [addr, peer] : peers_) {
        snapshot.push_back(peer);
      }
    }
    NotifyObserver(
        [snapshot](WifiP2pObserver* obs) { obs->OnPeersChanged(snapshot); });
  });
}

void AndroidWifiP2pManager::OnNativeGroupAndConnectionUpdated(
    bool is_group_owner,
    std::string interface_name,
    std::string ssid,
    int frequency_mhz,
    std::string local_iface_mac,
    std::string go_address,
    std::string peer_device_address,
    std::string local_ip,
    std::string peer_ip,
    int client_count) {
  PostToEventThread([this, is_group_owner,
                     interface_name = std::move(interface_name),
                     ssid = std::move(ssid), frequency_mhz,
                     local_iface_mac = std::move(local_iface_mac),
                     go_address = std::move(go_address),
                     peer_device_address = std::move(peer_device_address),
                     local_ip = std::move(local_ip),
                     peer_ip = std::move(peer_ip), client_count]() {
    bool emit_group_started = false;
    bool emit_conn_ready = false;
    bool emit_go_ip_unsupported = false;
    bool start_ip_timer = false;
    uint64_t active_gen = 0;
    WifiP2pGroup group_snapshot;
    WifiP2pConnection conn_snapshot;

    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (state_ == WifiP2pState::kUninitialized ||
          state_ == WifiP2pState::kDisconnecting) {
        return;
      }

      WifiP2pGroup group;
      group.interface_name = interface_name;
      group.role =
          is_group_owner ? WifiP2pGroupRole::kOwner : WifiP2pGroupRole::kClient;
      group.ssid = ssid;
      group.frequency_mhz = frequency_mhz;
      group.local_interface_address = local_iface_mac;
      group.group_owner_address = go_address;

      std::string norm_peer;
      if (NormalizeMacAddress(peer_device_address, &norm_peer)) {
        target_peer_dev_addr_ = norm_peer;
      }

      if (state_ == WifiP2pState::kIdle ||
          state_ == WifiP2pState::kConnecting) {
        discovering_ = false;
        listening_ = false;
        current_group_ = group;
        current_connection_.reset();
        state_ = WifiP2pState::kGroupFormed;
        active_gen = ++connection_generation_;
        group_snapshot = group;
        emit_group_started = true;
        start_ip_timer = true;
      } else if (current_group_) {
        // Refresh group fields if requestGroupInfo filled in interface/SSID.
        if (!group.interface_name.empty()) {
          current_group_->interface_name = group.interface_name;
        }
        if (!group.ssid.empty()) {
          current_group_->ssid = group.ssid;
        }
        if (group.frequency_mhz > 0) {
          current_group_->frequency_mhz = group.frequency_mhz;
        }
        if (!group.local_interface_address.empty()) {
          current_group_->local_interface_address =
              group.local_interface_address;
        }
        if (!group.group_owner_address.empty()) {
          current_group_->group_owner_address = group.group_owner_address;
        }
      }

      // Strictly enforce: NEVER substitute local GO address as peer_ip, and
      // NEVER fire OnConnectionReady until BOTH local_ip and peer_ip are
      // confirmed and distinct.
      if (state_ == WifiP2pState::kGroupFormed && !local_ip.empty() &&
          !peer_ip.empty() && local_ip != peer_ip) {
        WifiP2pConnection conn;
        conn.group = *current_group_;
        conn.peer_device_address = target_peer_dev_addr_;
        conn.local_ip = local_ip;
        conn.peer_ip = peer_ip;
        current_connection_ = conn;
        state_ = WifiP2pState::kConnected;
        conn_snapshot = conn;
        emit_conn_ready = true;
      } else if (state_ == WifiP2pState::kGroupFormed && is_group_owner &&
                 client_count > 0 && !can_resolve_go_client_ip_ &&
                 !reported_go_ip_unsupported_) {
        // Client joined our GO group, but this Android SDK level (API 29..34)
        // restricts client IP visibility to normal apps. Report NOT_SUPPORTED
        // explicitly instead of faking OnConnectionReady().
        reported_go_ip_unsupported_ = true;
        emit_go_ip_unsupported = true;
      }
    }

    if (emit_group_started) {
      NotifyObserver([group_snapshot](WifiP2pObserver* obs) {
        obs->OnGroupStarted(group_snapshot);
      });
    }
    if (emit_conn_ready) {
      NotifyObserver([conn_snapshot](WifiP2pObserver* obs) {
        obs->OnConnectionReady(conn_snapshot);
      });
    } else if (emit_go_ip_unsupported) {
      NotifyObserver([](WifiP2pObserver* obs) { obs->OnError(NOT_SUPPORTED); });
    } else if (start_ip_timer) {
      StartIpResolutionTimerOnLoop(active_gen);
    }
  });
}

void AndroidWifiP2pManager::OnNativeGroupRemoved() {
  PostToEventThread([this]() {
    bool should_notify = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (state_ == WifiP2pState::kGroupFormed ||
          state_ == WifiP2pState::kConnected ||
          state_ == WifiP2pState::kDisconnecting) {
        ++connection_generation_;
        ResetConnectionContextLocked();
        state_ = WifiP2pState::kIdle;
        should_notify = true;
      }
    }
    if (should_notify) {
      NotifyObserver([](WifiP2pObserver* obs) { obs->OnDisconnected(); });
    }
  });
}

void AndroidWifiP2pManager::OnNativeChannelDisconnected() {
  PostToEventThread([this]() {
    bool was_active = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (state_ == WifiP2pState::kUninitialized) {
        return;
      }
      was_active = (state_ == WifiP2pState::kConnecting ||
                    state_ == WifiP2pState::kGroupFormed ||
                    state_ == WifiP2pState::kConnected);
      ++connection_generation_;
      discovering_ = false;
      listening_ = false;
      ResetConnectionContextLocked();
      state_ = WifiP2pState::kIdle;
    }
    NotifyObserver([](WifiP2pObserver* obs) { obs->OnError(DEAD_OBJECT); });
    if (was_active) {
      NotifyObserver([](WifiP2pObserver* obs) { obs->OnDisconnected(); });
    }
  });
}

void AndroidWifiP2pManager::OnNativeActionSucceeded(std::string operation) {
  PostToEventThread([this, operation = std::move(operation)]() {
    if (operation == "discoverPeers") {
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        discovering_ = true;
      }
      NotifyObserver(
          [](WifiP2pObserver* obs) { obs->OnDiscoveryStateChanged(true); });
    } else if (operation == "stopPeerDiscovery") {
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        discovering_ = false;
      }
      NotifyObserver(
          [](WifiP2pObserver* obs) { obs->OnDiscoveryStateChanged(false); });
    } else if (operation == "startListening") {
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        listening_ = true;
      }
      NotifyObserver(
          [](WifiP2pObserver* obs) { obs->OnListenStateChanged(true); });
    } else if (operation == "stopListening") {
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        listening_ = false;
      }
      NotifyObserver(
          [](WifiP2pObserver* obs) { obs->OnListenStateChanged(false); });
    } else if (operation == "setDeviceName") {
      WifiP2pLocalDevice snapshot;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!pending_device_name_.empty()) {
          local_device_.device_name = pending_device_name_;
        }
        snapshot = local_device_;
      }
      NotifyObserver([snapshot](WifiP2pObserver* obs) {
        obs->OnLocalDeviceChanged(snapshot);
      });
    } else if (operation == "setWfdInfo") {
      WifiP2pLocalDevice snapshot;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        local_device_.wfd_subelements = pending_wfd_subelements_;
        snapshot = local_device_;
      }
      NotifyObserver([snapshot](WifiP2pObserver* obs) {
        obs->OnLocalDeviceChanged(snapshot);
      });
    } else if (operation == "cancelConnect" || operation == "removeGroup") {
      bool should_notify = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ == WifiP2pState::kDisconnecting) {
          ++connection_generation_;
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
          should_notify = true;
        }
      }
      if (should_notify) {
        NotifyObserver([](WifiP2pObserver* obs) { obs->OnDisconnected(); });
      }
    }
  });
}

void AndroidWifiP2pManager::OnNativeActionFailed(std::string operation,
                                                 int reason_code) {
  PostToEventThread([this, operation = std::move(operation), reason_code]() {
    if (operation == "setDeviceName") {
      AVE_LOG(LS_WARNING) << "AndroidWifiP2pManager: setDeviceName failed "
                             "(reason="
                          << reason_code << ")";
      return;
    }
    status_t err = MapWifiP2pFailureReason(reason_code);
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (operation == "connect" && state_ == WifiP2pState::kConnecting) {
        ++connection_generation_;
        ResetConnectionContextLocked();
        state_ = WifiP2pState::kIdle;
      } else if ((operation == "cancelConnect" || operation == "removeGroup") &&
                 state_ == WifiP2pState::kDisconnecting) {
        ++connection_generation_;
        ResetConnectionContextLocked();
        state_ = WifiP2pState::kIdle;
      }
    }
    NotifyObserver([err](WifiP2pObserver* obs) { obs->OnError(err); });
  });
}

void AndroidWifiP2pManager::StartConnectTimerOnLoop(uint64_t gen) {
  auto token = alive_token_;
  int timeout_ms =
      config_.connect_timeout_ms > 0 ? config_.connect_timeout_ms : 30000;
  event_thread_->PostDelayedTask(
      [this, token, gen]() {
        if (!token || !token->alive.load()) {
          return;
        }
        jni_zero::ScopedJavaGlobalRef<jobject> bridge;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          if (connection_generation_ != gen ||
              state_ != WifiP2pState::kConnecting) {
            return;
          }
          ++connection_generation_;
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
          bridge = j_bridge_;
        }
        if (bridge.obj()) {
          JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
          if (env) {
            JniWifiP2pBridgeCancelConnect(env, bridge);
          }
        }
        NotifyObserver([](WifiP2pObserver* obs) { obs->OnError(TIMED_OUT); });
      },
      timeout_ms);
}

void AndroidWifiP2pManager::StartIpResolutionTimerOnLoop(uint64_t gen) {
  auto token = alive_token_;
  int timeout_ms =
      config_.ip_config_timeout_ms > 0 ? config_.ip_config_timeout_ms : 15000;
  event_thread_->PostDelayedTask(
      [this, token, gen]() {
        if (!token || !token->alive.load()) {
          return;
        }
        bool timed_out = false;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          if (connection_generation_ == gen &&
              state_ == WifiP2pState::kGroupFormed &&
              !reported_go_ip_unsupported_) {
            timed_out = true;
          }
        }
        if (timed_out) {
          NotifyObserver([](WifiP2pObserver* obs) { obs->OnError(TIMED_OUT); });
        }
      },
      timeout_ms);

  ScheduleGroupRefreshOnLoop(gen);
}

void AndroidWifiP2pManager::ScheduleGroupRefreshOnLoop(uint64_t gen) {
  auto token = alive_token_;
  event_thread_->PostDelayedTask(
      [this, token, gen]() {
        if (!token || !token->alive.load()) {
          return;
        }
        jni_zero::ScopedJavaGlobalRef<jobject> bridge;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          if (connection_generation_ != gen ||
              state_ != WifiP2pState::kGroupFormed ||
              reported_go_ip_unsupported_) {
            return;
          }
          bridge = j_bridge_;
        }
        if (bridge.obj()) {
          JNIEnv* env = ave::jni::AttachCurrentThreadIfNeeded();
          if (env) {
            JniWifiP2pBridgeRefreshConnectionState(env, bridge);
          }
        }
        ScheduleGroupRefreshOnLoop(gen);
      },
      kAndroidGroupPollMs);
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
