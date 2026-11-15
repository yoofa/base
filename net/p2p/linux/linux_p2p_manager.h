/*
 * linux_p2p_manager.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_P2P_LINUX_LINUX_P2P_MANAGER_H_
#define BASE_NET_P2P_LINUX_LINUX_P2P_MANAGER_H_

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
#include "base/net/p2p/linux/ip_configurator.h"
#include "base/net/p2p/linux/wpa_ctrl_connection.h"
#include "base/net/p2p/linux/wpa_event_parser.h"
#include "base/net/p2p/p2p_manager.h"
#include "base/net/socket_thread.h"
#include "base/task_util/task_runner.h"

namespace ave {
namespace base {
namespace net {
namespace p2p {

class LinuxP2PManager final : public P2PManager {
 public:
  explicit LinuxP2PManager(
      const P2PConfig& config,
      std::unique_ptr<WpaCtrlChannelFactory> channel_factory = nullptr,
      std::unique_ptr<IpConfigurator> ip_configurator = nullptr);
  ~LinuxP2PManager() override;

  LinuxP2PManager(const LinuxP2PManager&) = delete;
  LinuxP2PManager& operator=(const LinuxP2PManager&) = delete;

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

 private:
  class EventDispatcher;
  struct CallbackGate {
    std::mutex mutex;
    bool active = true;
    P2PObserver* observer = nullptr;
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

  void NotifyObserver(std::function<void(P2PObserver*)> fn);

  const P2PConfig config_;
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
  P2PState state_ = P2PState::kUninitialized;
  bool discovering_ = false;
  bool listening_ = false;
  P2PLocalDevice local_device_;
  std::set<uint8_t> configured_wfd_ids_;
  std::map<std::string, P2PPeer> peers_;

  std::optional<P2PConnectionRequest> pending_inbound_request_;
  int64_t pending_inbound_timestamp_ms_ = 0;

  uint64_t lifecycle_epoch_ = 0;
  uint64_t connection_generation_ = 0;
  std::string target_peer_dev_addr_;
  std::string target_peer_iface_addr_;
  std::set<std::string> connected_sta_macs_;
  std::string hinted_sta_ip_;
  std::optional<P2PGroup> current_group_;
  std::optional<P2PConnection> current_connection_;

  // Owned and accessed on event_thread_ (Command calls synchronized
  // internally).
  std::unique_ptr<WpaCtrlChannel> main_channel_;
  std::unique_ptr<EventDispatcher> main_dispatcher_;
  std::unique_ptr<WpaCtrlChannel> group_channel_;
  std::unique_ptr<EventDispatcher> group_dispatcher_;
};

}  // namespace p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_P2P_LINUX_LINUX_P2P_MANAGER_H_
