/*
 * wifi_p2p_manager_unittest.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/wifi_p2p_manager.h"

#include <sys/eventfd.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "base/errors.h"
#include "base/net/wifi_p2p/linux/ip_configurator.h"
#include "base/net/wifi_p2p/linux/linux_wifi_p2p_manager.h"
#include "base/net/wifi_p2p/linux/wpa_ctrl_connection.h"
#include "base/net/wifi_p2p/wfd_subelements.h"
#include "base/task_util/default_task_runner_factory.h"
#include "test/gtest.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {
namespace {

class SharedFakeBus {
 public:
  class Endpoint {
   public:
    Endpoint() : efd_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}
    ~Endpoint() { Close(); }

    int fd() const {
      std::lock_guard<std::mutex> lock(mutex_);
      return efd_;
    }

    void Close() {
      std::lock_guard<std::mutex> lock(mutex_);
      if (efd_ >= 0) {
        close(efd_);
        efd_ = -1;
      }
    }

    void PushEvent(const std::string& msg) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (efd_ < 0) {
        return;
      }
      queue_.push_back(msg);
      uint64_t inc = 1;
      ssize_t unused = write(efd_, &inc, sizeof(inc));
      (void)unused;
    }

    void TriggerFatal() {
      std::lock_guard<std::mutex> lock(mutex_);
      broken_ = true;
      if (efd_ >= 0) {
        uint64_t inc = 1;
        ssize_t unused = write(efd_, &inc, sizeof(inc));
        (void)unused;
      }
    }

    bool PopEvent(std::string* out, bool* fatal) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (broken_) {
        if (fatal) {
          *fatal = true;
        }
        return false;
      }
      if (queue_.empty()) {
        if (efd_ >= 0) {
          uint64_t val = 0;
          ssize_t unused = read(efd_, &val, sizeof(val));
          (void)unused;
        }
        return false;
      }
      *out = std::move(queue_.front());
      queue_.pop_front();
      if (queue_.empty() && efd_ >= 0) {
        uint64_t val = 0;
        ssize_t unused = read(efd_, &val, sizeof(val));
        (void)unused;
      }
      return true;
    }

   private:
    mutable std::mutex mutex_;
    int efd_ = -1;
    bool broken_ = false;
    std::deque<std::string> queue_;
  };

  SharedFakeBus() {
    responses_["PING"] = "PONG";
    responses_["STATUS"] =
        "wpa_state=SCANNING\np2p_device_address=02:00:11:22:33:44\n"
        "address=00:00:11:22:33:44\n";
  }

  void SetResponse(const std::string& prefix_or_cmd, const std::string& reply) {
    std::lock_guard<std::mutex> lock(mutex_);
    responses_[prefix_or_cmd] = reply;
  }

  void AllowSocketPath(const std::string& path, bool allow) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (allow) {
      disallowed_paths_.erase(path);
    } else {
      disallowed_paths_[path] = true;
    }
  }

  bool IsPathAllowed(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return disallowed_paths_.count(path) == 0;
  }

  std::shared_ptr<Endpoint> GetOrCreateEndpoint(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& ep = endpoints_[path];
    if (!ep) {
      ep = std::make_shared<Endpoint>();
    }
    return ep;
  }

  void EmitEvent(const std::string& path, const std::string& raw_event) {
    auto ep = GetOrCreateEndpoint(path);
    ep->PushEvent(raw_event);
  }

  status_t HandleRequest(const std::string& cmd, std::string* reply) {
    std::lock_guard<std::mutex> lock(mutex_);
    commands_.push_back(cmd);
    cv_.notify_all();

    auto exact = responses_.find(cmd);
    if (exact != responses_.end()) {
      *reply = exact->second;
      return (*reply == "FAIL") ? FAILED_TRANSACTION : OK;
    }
    for (const auto& [k, v] : responses_) {
      if (cmd.rfind(k, 0) == 0) {
        *reply = v;
        return (*reply == "FAIL") ? FAILED_TRANSACTION : OK;
      }
    }
    *reply = "OK";
    return OK;
  }

  bool WaitForCommandPrefix(const std::string& prefix, int timeout_ms = 2000) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                        [this, &prefix]() {
                          for (const auto& c : commands_) {
                            if (c.rfind(prefix, 0) == 0) {
                              return true;
                            }
                          }
                          return false;
                        });
  }

  int CountCommandPrefix(const std::string& prefix) const {
    std::lock_guard<std::mutex> lock(mutex_);
    int count = 0;
    for (const auto& c : commands_) {
      if (c.rfind(prefix, 0) == 0) {
        ++count;
      }
    }
    return count;
  }

  std::vector<std::string> GetCommands() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return commands_;
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::map<std::string, std::shared_ptr<Endpoint>> endpoints_;
  std::map<std::string, std::string> responses_;
  std::map<std::string, bool> disallowed_paths_;
  std::vector<std::string> commands_;
};

class MockWpaCtrlChannel final : public WpaCtrlChannel {
 public:
  explicit MockWpaCtrlChannel(std::shared_ptr<SharedFakeBus> bus)
      : bus_(std::move(bus)) {}

  status_t Open(const std::string& ctrl_path) override {
    if (!bus_->IsPathAllowed(ctrl_path)) {
      return NAME_NOT_FOUND;
    }
    endpoint_ = bus_->GetOrCreateEndpoint(ctrl_path);
    open_ = true;
    return OK;
  }

  status_t OpenEventOnly(const std::string& ctrl_path) override {
    if (!bus_->IsPathAllowed(ctrl_path)) {
      return NAME_NOT_FOUND;
    }
    endpoint_ = bus_->GetOrCreateEndpoint(ctrl_path);
    open_ = true;
    return OK;
  }

  void Close() override {
    open_ = false;
    endpoint_.reset();
  }

  status_t Request(const std::string& command, std::string* reply) override {
    if (!open_) {
      return NO_INIT;
    }
    return bus_->HandleRequest(command, reply);
  }

  int GetEventFd() const override {
    return (open_ && endpoint_) ? endpoint_->fd() : -1;
  }

  bool ReceiveEvent(std::string* event_out, bool* fatal_error) override {
    if (fatal_error) {
      *fatal_error = false;
    }
    if (!open_ || !endpoint_) {
      return false;
    }
    return endpoint_->PopEvent(event_out, fatal_error);
  }

 private:
  std::shared_ptr<SharedFakeBus> bus_;
  std::shared_ptr<SharedFakeBus::Endpoint> endpoint_;
  bool open_ = false;
};

class MockWpaCtrlFactory final : public WpaCtrlChannelFactory {
 public:
  explicit MockWpaCtrlFactory(std::shared_ptr<SharedFakeBus> bus)
      : bus_(std::move(bus)) {}

  std::unique_ptr<WpaCtrlChannel> CreateChannel() override {
    return std::make_unique<MockWpaCtrlChannel>(bus_);
  }

 private:
  std::shared_ptr<SharedFakeBus> bus_;
};

struct FakeIpState {
  std::mutex mutex;
  std::string group_mac = "06:00:11:22:33:44";
  status_t start_go_status = OK;
  status_t start_gc_status = OK;
  status_t poll_status = E_AGAIN;
  std::string local_ip;
  std::string peer_ip;
  int cleanup_calls = 0;
  std::set<std::string> last_queried_macs;
};

class FakeIpConfigurator final : public IpConfigurator {
 public:
  explicit FakeIpConfigurator(std::shared_ptr<FakeIpState> state)
      : state_(std::move(state)) {}

  std::string GetInterfaceMacAddress(const std::string& /*ifname*/) override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->group_mac;
  }

  status_t StartGroupOwner(const GoIpConfig& config) override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->local_ip.empty()) {
      state_->local_ip = config.local_ip;
    }
    return state_->start_go_status;
  }

  status_t PollGroupOwnerAddresses(const std::set<std::string>& macs,
                                   bool /*allow_single*/,
                                   std::string* local_ip,
                                   std::string* peer_ip) override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->last_queried_macs = macs;
    if (state_->poll_status == OK) {
      *local_ip = state_->local_ip;
      *peer_ip = state_->peer_ip;
    }
    return state_->poll_status;
  }

  status_t StartGroupClient(const std::string& /*ifname*/) override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->start_gc_status;
  }

  status_t PollGroupClientAddresses(const std::set<std::string>& macs,
                                    std::string* local_ip,
                                    std::string* peer_ip) override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->last_queried_macs = macs;
    if (state_->poll_status == OK) {
      *local_ip = state_->local_ip;
      *peer_ip = state_->peer_ip;
    }
    return state_->poll_status;
  }

  void Cleanup() override {
    std::lock_guard<std::mutex> lock(state_->mutex);
    ++state_->cleanup_calls;
  }

 private:
  std::shared_ptr<FakeIpState> state_;
};

class RecordingObserver final : public WifiP2pObserver {
 public:
  void OnPeersChanged(const std::vector<WifiP2pPeer>& peers) override {
    std::lock_guard<std::mutex> lock(mutex_);
    last_peers_ = peers;
    ++peers_changed_count_;
    cv_.notify_all();
  }

  void OnConnectionRequested(const WifiP2pConnectionRequest& request) override {
    std::lock_guard<std::mutex> lock(mutex_);
    requests_.push_back(request);
    cv_.notify_all();
  }

  void OnGroupStarted(const WifiP2pGroup& group) override {
    std::lock_guard<std::mutex> lock(mutex_);
    groups_.push_back(group);
    events_order_.push_back("GroupStarted");
    cv_.notify_all();
  }

  void OnConnectionReady(const WifiP2pConnection& connection) override {
    std::lock_guard<std::mutex> lock(mutex_);
    connections_.push_back(connection);
    events_order_.push_back("ConnectionReady");
    cv_.notify_all();
  }

  void OnDisconnected() override {
    std::lock_guard<std::mutex> lock(mutex_);
    ++disconnected_count_;
    events_order_.push_back("Disconnected");
    cv_.notify_all();
  }

  void OnError(status_t error) override {
    std::lock_guard<std::mutex> lock(mutex_);
    errors_.push_back(error);
    events_order_.push_back("Error");
    cv_.notify_all();
  }

  bool WaitUntil(std::function<bool()> pred, int timeout_ms = 2000) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                        std::move(pred));
  }

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<WifiP2pPeer> last_peers_;
  int peers_changed_count_ = 0;
  std::vector<WifiP2pConnectionRequest> requests_;
  std::vector<WifiP2pGroup> groups_;
  std::vector<WifiP2pConnection> connections_;
  int disconnected_count_ = 0;
  std::vector<status_t> errors_;
  std::vector<std::string> events_order_;
};

class WifiP2pManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    bus_ = std::make_shared<SharedFakeBus>();
    ip_state_ = std::make_shared<FakeIpState>();
    config_.ctrl_path = "/tmp/fake_wpa/wlan1";
    config_.ctrl_dir = "/tmp/fake_wpa";
    config_.connect_timeout_ms = 300;
    config_.ip_config_timeout_ms = 300;
  }

  std::unique_ptr<LinuxWifiP2pManager> MakeManager(const WifiP2pConfig& cfg) {
    return std::make_unique<LinuxWifiP2pManager>(
        cfg, std::make_unique<MockWpaCtrlFactory>(bus_),
        std::make_unique<FakeIpConfigurator>(ip_state_));
  }

  std::shared_ptr<SharedFakeBus> bus_;
  std::shared_ptr<FakeIpState> ip_state_;
  WifiP2pConfig config_;
};

TEST_F(WifiP2pManagerTest,
       RejectsOperationsBeforeInitializeAndReadsLocalAddress) {
  auto mgr = MakeManager(config_);
  EXPECT_EQ(mgr->StartDiscovery(), NO_INIT);
  EXPECT_EQ(mgr->Connect({"aa:bb:cc:dd:ee:ff"}), NO_INIT);

  ASSERT_EQ(mgr->Initialize(), OK);
  EXPECT_EQ(mgr->Initialize(), ALREADY_EXISTS);
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kIdle);
  EXPECT_EQ(mgr->GetLocalDevice().device_address, "02:00:11:22:33:44");
  mgr->Shutdown();
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kUninitialized);
}

TEST_F(WifiP2pManagerTest, PeerLifecycleAddUpdateEnrichAndLost) {
  RecordingObserver obs;
  auto mgr = MakeManager(config_);
  mgr->SetObserver(&obs);
  ASSERT_EQ(mgr->Initialize(), OK);

  bus_->SetResponse("P2P_PEER aa:bb:cc:dd:ee:ff",
                    "aa:bb:cc:dd:ee:ff\n"
                    "device_name=Phone Updated\n"
                    "intended_addr=aa:bb:cc:dd:ee:80\n"
                    "wfd_subelems=00000600101c440032\n");

  bus_->EmitEvent(
      config_.ctrl_path,
      "<3>P2P-DEVICE-FOUND aa:bb:cc:dd:ee:ff p2p_dev_addr=aa:bb:cc:dd:ee:ff "
      "name='Phone Initial' config_methods=0x188 dev_capab=0x25 "
      "group_capab=0x0 new=1");

  ASSERT_TRUE(obs.WaitUntil([&]() {
    return !obs.last_peers_.empty() &&
           obs.last_peers_[0].device_name == "Phone Updated" &&
           obs.last_peers_[0].interface_address == "aa:bb:cc:dd:ee:80" &&
           !obs.last_peers_[0].wfd_subelements.empty();
  }));

  auto peers = mgr->GetPeers();
  ASSERT_EQ(peers.size(), 1u);
  EXPECT_EQ(peers[0].device_address, "aa:bb:cc:dd:ee:ff");
  EXPECT_EQ(peers[0].interface_address, "aa:bb:cc:dd:ee:80");
  EXPECT_EQ(BytesToHex(peers[0].wfd_subelements), "00000600101c440032");

  bus_->EmitEvent(config_.ctrl_path,
                  "<3>P2P-DEVICE-LOST p2p_dev_addr=aa:bb:cc:dd:ee:ff");
  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.last_peers_.empty(); }));
  EXPECT_TRUE(mgr->GetPeers().empty());
  mgr->Shutdown();
}

TEST_F(WifiP2pManagerTest, WfdSubelementsConfigureAndClearCommands) {
  auto mgr = MakeManager(config_);
  ASSERT_EQ(mgr->Initialize(), OK);

  std::vector<uint8_t> sink_wfd;
  ASSERT_TRUE(HexToBytes("00000600111c440032", &sink_wfd));
  ASSERT_EQ(mgr->SetWfdSubelements(sink_wfd), OK);
  ASSERT_TRUE(bus_->WaitForCommandPrefix("WFD_SUBELEM_SET 0 000600111c440032"));
  EXPECT_EQ(bus_->CountCommandPrefix("SET wifi_display 1"), 1);

  ASSERT_EQ(mgr->SetWfdSubelements({}), OK);
  ASSERT_TRUE(bus_->WaitForCommandPrefix("SET wifi_display 0"));
  EXPECT_EQ(bus_->CountCommandPrefix("WFD_SUBELEM_SET 0 "), 1);
  mgr->Shutdown();
}

TEST_F(WifiP2pManagerTest,
       GroupOwnerFullFlowSeparatesGroupStartedAndConnectionReady) {
  RecordingObserver obs;
  auto mgr = MakeManager(config_);
  mgr->SetObserver(&obs);
  ASSERT_EQ(mgr->Initialize(), OK);

  WifiP2pConnectConfig conn_cfg;
  conn_cfg.peer_address = "11:22:33:44:55:66";
  conn_cfg.group_owner_intent = 15;
  ASSERT_EQ(mgr->Connect(conn_cfg), OK);
  // Duplicate connect while Connecting must be rejected.
  EXPECT_EQ(mgr->Connect(conn_cfg), ALREADY_EXISTS);
  ASSERT_TRUE(bus_->WaitForCommandPrefix(
      "P2P_CONNECT 11:22:33:44:55:66 pbc go_intent=15"));

  bus_->EmitEvent(
      config_.ctrl_path,
      "<3>P2P-GO-NEG-SUCCESS role=GO freq=5180 ht40=1 "
      "peer_dev=11:22:33:44:55:66 peer_iface=11:22:33:44:55:e6 wps_method=PBC");
  bus_->EmitEvent(
      config_.ctrl_path,
      "<3>P2P-GROUP-STARTED p2p-wlan1-0 GO ssid=\"DIRECT-test\" freq=5180 "
      "go_dev_addr=02:00:11:22:33:44");

  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.groups_.size() == 1u; }));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kGroupFormed);
  // OnConnectionReady MUST NOT fire before Peer IP is assigned!
  EXPECT_TRUE(obs.connections_.empty());
  EXPECT_EQ(obs.groups_[0].local_interface_address, "06:00:11:22:33:44");

  // Emit AP-STA-CONNECTED on the separate Group Interface control socket!
  {
    std::lock_guard<std::mutex> lock(ip_state_->mutex);
    ip_state_->peer_ip = "192.168.49.12";
    ip_state_->poll_status = OK;
  }
  bus_->EmitEvent("/tmp/fake_wpa/p2p-wlan1-0",
                  "<3>AP-STA-CONNECTED 11:22:33:44:55:e6 "
                  "p2p_dev_addr=11:22:33:44:55:66");

  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.connections_.size() == 1u; }));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kConnected);
  EXPECT_EQ(obs.connections_[0].local_ip, "192.168.49.1");
  EXPECT_EQ(obs.connections_[0].peer_ip, "192.168.49.12");
  EXPECT_EQ(obs.connections_[0].peer_device_address, "11:22:33:44:55:66");
  EXPECT_EQ(obs.connections_[0].peer_interface_address, "11:22:33:44:55:e6");
  ASSERT_GE(obs.events_order_.size(), 2u);
  EXPECT_EQ(obs.events_order_[0], "GroupStarted");
  EXPECT_EQ(obs.events_order_[1], "ConnectionReady");

  // Disconnect and verify reconnect works cleanly.
  ASSERT_EQ(mgr->Disconnect(), OK);
  ASSERT_TRUE(bus_->WaitForCommandPrefix("P2P_GROUP_REMOVE p2p-wlan1-0"));
  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.disconnected_count_ == 1; }));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kIdle);

  // Reconnect after disconnect succeeds.
  EXPECT_EQ(mgr->Connect(conn_cfg), OK);
  mgr->Shutdown();
}

TEST_F(WifiP2pManagerTest, InboundRequestDeduplicationAndClientModeReady) {
  RecordingObserver obs;
  auto mgr = MakeManager(config_);
  mgr->SetObserver(&obs);
  ASSERT_EQ(mgr->Initialize(), OK);

  // Both PROV-DISC-PBC-REQ and GO-NEG-REQUEST arrive from the same peer.
  bus_->EmitEvent(config_.ctrl_path,
                  "<3>P2P-PROV-DISC-PBC-REQ aa:bb:cc:00:11:22 "
                  "p2p_dev_addr=aa:bb:cc:00:11:22 name='SourcePhone'");
  bus_->EmitEvent(config_.ctrl_path,
                  "<3>P2P-GO-NEG-REQUEST aa:bb:cc:00:11:22 "
                  "dev_passwd_id=4 go_intent=14");

  ASSERT_TRUE(obs.WaitUntil([&]() { return !obs.requests_.empty(); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(obs.requests_.size(), 1u);

  ASSERT_EQ(mgr->AcceptConnection("aa:bb:cc:00:11:22", ""), OK);
  ASSERT_TRUE(bus_->WaitForCommandPrefix("P2P_CONNECT aa:bb:cc:00:11:22 pbc"));

  // Retransmitted GO-NEG-REQUEST during negotiation must NOT issue another
  // P2P_CONNECT.
  bus_->EmitEvent(config_.ctrl_path,
                  "<3>P2P-GO-NEG-REQUEST aa:bb:cc:00:11:22 "
                  "dev_passwd_id=4 go_intent=14");
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(bus_->CountCommandPrefix("P2P_CONNECT"), 1);

  {
    std::lock_guard<std::mutex> lock(ip_state_->mutex);
    ip_state_->local_ip = "192.168.49.5";
    ip_state_->peer_ip = "192.168.49.1";
    ip_state_->poll_status = OK;
  }
  bus_->EmitEvent(
      config_.ctrl_path,
      "<3>P2P-GROUP-STARTED p2p-wlan1-0 client ssid=\"DIRECT-go\" freq=2412 "
      "go_dev_addr=aa:bb:cc:00:11:22");

  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.connections_.size() == 1u; }));
  EXPECT_EQ(obs.connections_[0].group.role, WifiP2pGroupRole::kClient);
  EXPECT_EQ(obs.connections_[0].local_ip, "192.168.49.5");
  EXPECT_EQ(obs.connections_[0].peer_ip, "192.168.49.1");
  mgr->Shutdown();
}

TEST_F(WifiP2pManagerTest, CancelFailureAndTimeoutsRecoverToIdle) {
  config_.connect_timeout_ms = 120;
  config_.ip_config_timeout_ms = 150;

  RecordingObserver obs;
  auto mgr = MakeManager(config_);
  mgr->SetObserver(&obs);
  ASSERT_EQ(mgr->Initialize(), OK);

  // 1. CancelConnect
  ASSERT_EQ(mgr->Connect({"aa:bb:cc:dd:ee:01"}), OK);
  ASSERT_EQ(mgr->CancelConnect(), OK);
  ASSERT_TRUE(bus_->WaitForCommandPrefix("P2P_CANCEL"));
  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.disconnected_count_ == 1; }));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kIdle);

  // 2. Connect negotiation timeout
  ASSERT_EQ(mgr->Connect({"aa:bb:cc:dd:ee:02"}), OK);
  ASSERT_TRUE(obs.WaitUntil([&]() {
    return !obs.errors_.empty() && obs.errors_.back() == TIMED_OUT;
  }));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kIdle);

  // 3. Group formed -> IP config timeout tears down group cleanly
  {
    std::lock_guard<std::mutex> lock(ip_state_->mutex);
    ip_state_->poll_status = E_AGAIN;
  }
  bus_->EmitEvent(
      config_.ctrl_path,
      "<3>P2P-GROUP-STARTED p2p-wlan1-0 GO ssid=\"DIRECT-to\" freq=2462 "
      "go_dev_addr=02:00:11:22:33:44");
  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.disconnected_count_ == 2; }));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kIdle);
  EXPECT_GE(obs.errors_.size(), 2u);
  mgr->Shutdown();
}

TEST_F(WifiP2pManagerTest, ShutdownSuppressesAllDelayedAndQueuedCallbacks) {
  auto runner_factory = CreateDefaultTaskRunnerFactory();
  TaskRunner cb_runner(runner_factory->CreateTaskRunner(
      "test_cb_runner", TaskRunnerFactory::Priority::NORMAL));
  config_.callback_runner = &cb_runner;
  config_.connect_timeout_ms = 80;

  std::atomic<int> post_shutdown_callbacks{0};
  class StrictObserver final : public WifiP2pObserver {
   public:
    explicit StrictObserver(std::atomic<int>* counter,
                            std::atomic<bool>* closed)
        : counter_(counter), closed_(closed) {}
    void OnPeersChanged(const std::vector<WifiP2pPeer>&) override { Record(); }
    void OnConnectionRequested(const WifiP2pConnectionRequest&) override {
      Record();
    }
    void OnGroupStarted(const WifiP2pGroup&) override { Record(); }
    void OnConnectionReady(const WifiP2pConnection&) override { Record(); }
    void OnDisconnected() override { Record(); }
    void OnError(status_t) override { Record(); }

   private:
    void Record() {
      if (closed_->load()) {
        counter_->fetch_add(1);
      }
    }
    std::atomic<int>* counter_;
    std::atomic<bool>* closed_;
  };

  std::atomic<bool> closed{false};
  StrictObserver strict_obs(&post_shutdown_callbacks, &closed);

  auto mgr = MakeManager(config_);
  mgr->SetObserver(&strict_obs);
  ASSERT_EQ(mgr->Initialize(), OK);
  ASSERT_EQ(mgr->Connect({"aa:bb:cc:dd:ee:99"}), OK);
  bus_->EmitEvent(config_.ctrl_path,
                  "<3>P2P-DEVICE-FOUND aa:bb:cc:dd:ee:99 "
                  "p2p_dev_addr=aa:bb:cc:dd:ee:99 name='LatePeer' new=1");

  mgr->Shutdown();
  closed.store(true);
  mgr->SetObserver(nullptr);

  // Sleep well past connect_timeout_ms (80ms) to ensure delayed tasks fire.
  std::this_thread::sleep_for(std::chrono::milliseconds(180));
  EXPECT_EQ(post_shutdown_callbacks.load(), 0);
}

TEST_F(WifiP2pManagerTest, SupplicantTerminatingCleansUpActiveConnection) {
  RecordingObserver obs;
  auto mgr = MakeManager(config_);
  mgr->SetObserver(&obs);
  ASSERT_EQ(mgr->Initialize(), OK);

  {
    std::lock_guard<std::mutex> lock(ip_state_->mutex);
    ip_state_->local_ip = "192.168.49.1";
    ip_state_->peer_ip = "192.168.49.9";
    ip_state_->poll_status = OK;
  }
  bus_->EmitEvent(
      config_.ctrl_path,
      "<3>P2P-GROUP-STARTED p2p-wlan1-0 GO ssid=\"DIRECT-term\" freq=2412 "
      "go_dev_addr=02:00:11:22:33:44");
  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.connections_.size() == 1u; }));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kConnected);

  bus_->EmitEvent(config_.ctrl_path, "<3>CTRL-EVENT-TERMINATING ");
  ASSERT_TRUE(obs.WaitUntil([&]() {
    return obs.disconnected_count_ == 1 && !obs.errors_.empty() &&
           obs.errors_.back() == DEAD_OBJECT;
  }));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kIdle);
  EXPECT_FALSE(mgr->GetCurrentGroup().has_value());
  EXPECT_FALSE(mgr->GetCurrentConnection().has_value());
  mgr->Shutdown();
}

TEST_F(WifiP2pManagerTest,
       StaleConnectTimeoutDoesNotCancelSubsequentConnection) {
  config_.connect_timeout_ms = 120;
  RecordingObserver obs;
  auto mgr = MakeManager(config_);
  mgr->SetObserver(&obs);
  ASSERT_EQ(mgr->Initialize(), OK);

  // First connect started at t=0, cancelled immediately at t=10ms.
  ASSERT_EQ(mgr->Connect({"aa:bb:cc:dd:ee:10"}), OK);
  std::this_thread::sleep_for(std::chrono::milliseconds(15));
  ASSERT_EQ(mgr->CancelConnect(), OK);
  ASSERT_TRUE(obs.WaitUntil([&]() { return obs.disconnected_count_ == 1; }));

  // Second connect started at t=80ms; the first connection's 120ms timer fires
  // at t=120ms while the second connection is only 40ms old and MUST NOT abort
  // the second connection.
  std::this_thread::sleep_for(std::chrono::milliseconds(65));
  ASSERT_EQ(mgr->Connect({"aa:bb:cc:dd:ee:20"}), OK);
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  EXPECT_EQ(mgr->GetState(), WifiP2pState::kConnecting);
  EXPECT_TRUE(obs.errors_.empty());

  mgr->Shutdown();
}

}  // namespace
}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
