/*
 * linux_wifi_p2p_manager.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_LINUX_LINUX_WIFI_P2P_MANAGER_H_
#define BASE_NET_WIFI_P2P_LINUX_LINUX_WIFI_P2P_MANAGER_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "base/net/dispatcher.h"
#include "base/net/socket_thread.h"
#include "base/net/wifi_p2p/linux/ip_configurator.h"
#include "base/net/wifi_p2p/linux/wpa_ctrl_connection.h"
#include "base/net/wifi_p2p/linux/wpa_event_parser.h"
#include "base/net/wifi_p2p/wifi_p2p_manager.h"
#include "base/task_util/task_runner.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

class LinuxWifiP2pManager final : public WifiP2pManager {
 public:
  explicit LinuxWifiP2pManager(
      const WifiP2pConfig& config,
      std::unique_ptr<WpaCtrlChannelFactory> channel_factory = nullptr,
      std::unique_ptr<IpConfigurator> ip_configurator = nullptr);
  ~LinuxWifiP2pManager() override;

  LinuxWifiP2pManager(const LinuxWifiP2pManager&) = delete;
  LinuxWifiP2pManager& operator=(const LinuxWifiP2pManager&) = delete;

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

 private:
  class EventDispatcher;
  struct CallbackGate {
    std::mutex mutex;
    bool active = true;
    WifiP2pObserver* observer = nullptr;
    std::thread::id active_callback_tid{};
  };

  struct AliveToken {
    std::atomic<bool> alive{true};
  };

  void HandleEventReadable(WpaCtrlChannel* channel, bool is_group_channel);
  void ProcessParsedEventOnLoop(const WpaParsedEvent& ev);
  void RefreshPeerDetailsAsync(const std::string& device_address,
                               uint64_t epoch);
  void StartConnectTimerOnLoop(uint64_t gen);
  void StartIpConfigPollingOnLoop(uint64_t gen);
  void ScheduleNextIpPollOnLoop(uint64_t gen);
  void HandleChannelBrokenOnLoop();
  void AttachGroupMonitorOnLoop(const std::string& group_ifname);
  void DetachGroupMonitorOnLoop();
  void ResetConnectionContextLocked();

  void NotifyObserver(std::function<void(WifiP2pObserver*)> fn);

  const WifiP2pConfig config_;
  std::string primary_ifname_;
  std::string ctrl_dir_;

  std::unique_ptr<WpaCtrlChannelFactory> channel_factory_;
  std::unique_ptr<IpConfigurator> ip_configurator_;

  std::unique_ptr<SocketThread> owned_event_thread_;
  SocketThread* event_thread_ = nullptr;
  std::unique_ptr<TaskRunner> cmd_runner_;

  std::shared_ptr<CallbackGate> callback_gate_;
  std::shared_ptr<AliveToken> alive_token_;

  mutable std::mutex state_mutex_;
  WifiP2pState state_ = WifiP2pState::kUninitialized;
  bool discovering_ = false;
  bool listening_ = false;
  WifiP2pLocalDevice local_device_;
  std::set<uint8_t> configured_wfd_ids_;
  std::map<std::string, WifiP2pPeer> peers_;

  std::optional<WifiP2pConnectionRequest> pending_inbound_request_;
  bool pending_inbound_is_prov_disc_ = false;
  bool connecting_via_auth_ = false;
  int64_t pending_inbound_timestamp_ms_ = 0;

  uint64_t lifecycle_epoch_ = 0;
  uint64_t connection_generation_ = 0;
  std::string target_peer_dev_addr_;
  std::string target_peer_iface_addr_;
  std::set<std::string> connected_sta_macs_;
  std::string hinted_sta_ip_;
  std::optional<WifiP2pGroup> current_group_;
  std::optional<WifiP2pConnection> current_connection_;

  // Owned and accessed on event_thread_ (Command calls synchronized
  // internally).
  std::unique_ptr<WpaCtrlChannel> main_channel_;
  std::unique_ptr<EventDispatcher> main_dispatcher_;
  std::unique_ptr<WpaCtrlChannel> group_channel_;
  std::unique_ptr<EventDispatcher> group_dispatcher_;
};

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_LINUX_LINUX_WIFI_P2P_MANAGER_H_
