/*
 * android_wifi_p2p_manager.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_ANDROID_ANDROID_WIFI_P2P_MANAGER_H_
#define BASE_NET_WIFI_P2P_ANDROID_ANDROID_WIFI_P2P_MANAGER_H_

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

#include "base/net/socket_thread.h"
#include "base/net/wifi_p2p/wifi_p2p_manager.h"
#include "base/task_util/task_runner.h"
#include "third_party/jni_zero/java_refs.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

class AndroidWifiP2pManager final : public WifiP2pManager {
 public:
  explicit AndroidWifiP2pManager(const WifiP2pConfig& config);
  ~AndroidWifiP2pManager() override;

  AndroidWifiP2pManager(const AndroidWifiP2pManager&) = delete;
  AndroidWifiP2pManager& operator=(const AndroidWifiP2pManager&) = delete;

  status_t Initialize() override;
  void Shutdown() override;

  status_t SetDeviceName(const std::string& name) override;
  status_t SetWfdSubelements(const std::vector<uint8_t>& data) override;
  std::vector<uint8_t> GetWfdSubelements() const override;

  status_t StartDiscovery() override;
  status_t StopDiscovery() override;

  status_t StartListen() override;
  status_t StopListen() override;

  status_t Connect(const WifiP2pConnectConfig& config) override;
  status_t AcceptConnection(const std::string& peer_address,
                            const std::string& pin) override;
  status_t CancelConnect() override;
  status_t Disconnect() override;

  std::vector<WifiP2pPeer> GetPeers() const override;
  WifiP2pLocalDevice GetLocalDevice() const override;
  WifiP2pState GetState() const override;
  bool IsDiscovering() const override;
  bool IsListening() const override;
  std::optional<WifiP2pGroup> GetCurrentGroup() const override;
  std::optional<WifiP2pConnection> GetCurrentConnection() const override;

  void SetObserver(WifiP2pObserver* observer) override;

  // Invoked by JNI bridge (marshaled immediately onto event_thread_).
  void OnNativeP2pStateChanged(bool enabled);
  void OnNativeLocalDeviceChanged(std::string name, std::string address);
  void OnNativePeersUpdated(std::vector<WifiP2pPeer> peers);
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
    WifiP2pObserver* observer = nullptr;
  };

  struct AliveToken {
    std::atomic<bool> alive{true};
  };

  void PostToEventThread(std::function<void()> task);
  void NotifyObserver(std::function<void(WifiP2pObserver*)> fn);
  void StartConnectTimerOnLoop(uint64_t gen);
  void StartIpResolutionTimerOnLoop(uint64_t gen);
  void ScheduleGroupRefreshOnLoop(uint64_t gen);
  void ResetConnectionContextLocked();

  const WifiP2pConfig config_;
  std::unique_ptr<SocketThread> owned_event_thread_;
  SocketThread* event_thread_ = nullptr;

  std::shared_ptr<CallbackGate> callback_gate_;
  std::shared_ptr<AliveToken> alive_token_;

  jni_zero::ScopedJavaGlobalRef<jobject> j_bridge_;

  mutable std::mutex state_mutex_;
  WifiP2pState state_ = WifiP2pState::kUninitialized;
  bool p2p_enabled_ = true;
  bool discovering_ = false;
  bool listening_ = false;
  bool can_resolve_go_client_ip_ = false;
  bool reported_go_ip_unsupported_ = false;

  WifiP2pLocalDevice local_device_;
  std::string pending_device_name_;
  std::vector<uint8_t> pending_wfd_subelements_;
  std::map<std::string, WifiP2pPeer> peers_;

  uint64_t lifecycle_epoch_ = 0;
  uint64_t connection_generation_ = 0;
  std::string target_peer_dev_addr_;
  std::optional<WifiP2pGroup> current_group_;
  std::optional<WifiP2pConnection> current_connection_;
};

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_ANDROID_ANDROID_WIFI_P2P_MANAGER_H_
