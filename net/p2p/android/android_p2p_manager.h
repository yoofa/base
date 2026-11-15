/*
 * android_p2p_manager.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_P2P_ANDROID_ANDROID_P2P_MANAGER_H_
#define BASE_NET_P2P_ANDROID_ANDROID_P2P_MANAGER_H_

#include <jni.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "base/net/p2p/p2p_manager.h"
#include "base/net/socket_thread.h"
#include "base/task_util/task_runner.h"
#include "third_party/jni_zero/java_refs.h"

namespace ave {
namespace base {
namespace net {
namespace p2p {

class AndroidP2PManager final : public P2PManager {
 public:
  explicit AndroidP2PManager(const P2PConfig& config);
  ~AndroidP2PManager() override;

  AndroidP2PManager(const AndroidP2PManager&) = delete;
  AndroidP2PManager& operator=(const AndroidP2PManager&) = delete;

  status_t Initialize() override;
  void Shutdown() override;

  status_t SetDeviceName(const std::string& name) override;
  status_t SetWfdSubelements(const std::vector<uint8_t>& data) override;
  std::vector<uint8_t> GetWfdSubelements() const override;

  status_t StartDiscovery() override;
  status_t StopDiscovery() override;

  status_t StartListen() override;
  status_t StopListen() override;

  status_t Connect(const P2PConnectConfig& config) override;
  status_t AcceptConnection(const std::string& peer_address,
                            const std::string& pin) override;
  status_t CancelConnect() override;
  status_t Disconnect() override;

  std::vector<P2PPeer> GetPeers() const override;
  P2PLocalDevice GetLocalDevice() const override;
  P2PState GetState() const override;
  bool IsDiscovering() const override;
  bool IsListening() const override;
  std::optional<P2PGroup> GetCurrentGroup() const override;
  std::optional<P2PConnection> GetCurrentConnection() const override;

  void SetObserver(P2PObserver* observer) override;

  // Invoked by JNI bridge (marshaled immediately onto event_thread_).
  void OnNativeP2pStateChanged(bool enabled);
  void OnNativeLocalDeviceChanged(std::string name, std::string address);
  void OnNativePeersUpdated(std::vector<P2PPeer> peers);
  void OnNativeGroupAndConnectionUpdated(bool is_group_owner,
                                         std::string interface_name,
                                         std::string ssid,
                                         int frequency_mhz,
                                         std::string local_iface_mac,
                                         std::string go_address,
                                         std::string peer_device_address,
                                         std::string local_ip,
                                         std::string peer_ip,
                                         int client_count);
  void OnNativeGroupRemoved();
  void OnNativeChannelDisconnected();
  void OnNativeActionSucceeded(std::string operation);
  void OnNativeActionFailed(std::string operation, int reason_code);

 private:
  struct CallbackGate {
    std::mutex mutex;
    bool active = true;
    P2PObserver* observer = nullptr;
  };

  struct AliveToken {
    std::atomic<bool> alive{true};
  };

  void PostToEventThread(std::function<void()> task);
  void NotifyObserver(std::function<void(P2PObserver*)> fn);
  void StartConnectTimerOnLoop(uint64_t gen);
  void StartIpResolutionTimerOnLoop(uint64_t gen);
  void ScheduleGroupRefreshOnLoop(uint64_t gen);
  void ResetConnectionContextLocked();

  const P2PConfig config_;
  std::unique_ptr<SocketThread> owned_event_thread_;
  SocketThread* event_thread_ = nullptr;

  std::shared_ptr<CallbackGate> callback_gate_;
  std::shared_ptr<AliveToken> alive_token_;

  jni_zero::ScopedJavaGlobalRef<jobject> j_bridge_;

  mutable std::mutex state_mutex_;
  P2PState state_ = P2PState::kUninitialized;
  bool p2p_enabled_ = true;
  bool discovering_ = false;
  bool listening_ = false;
  bool can_resolve_go_client_ip_ = false;
  bool reported_go_ip_unsupported_ = false;

  P2PLocalDevice local_device_;
  std::vector<uint8_t> pending_wfd_subelements_;
  std::map<std::string, P2PPeer> peers_;

  uint64_t lifecycle_epoch_ = 0;
  uint64_t connection_generation_ = 0;
  std::string target_peer_dev_addr_;
  std::optional<P2PGroup> current_group_;
  std::optional<P2PConnection> current_connection_;
};

}  // namespace p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_P2P_ANDROID_ANDROID_P2P_MANAGER_H_
