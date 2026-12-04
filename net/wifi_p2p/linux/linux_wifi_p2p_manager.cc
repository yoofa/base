/*
 * linux_wifi_p2p_manager.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/linux/linux_wifi_p2p_manager.h"

#include <chrono>
#include <utility>

#include "base/logging.h"
#include "base/net/wifi_p2p/wfd_subelements.h"
#include "base/task_util/default_task_runner_factory.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

namespace {

constexpr int64_t kInboundDedupWindowMs = 10000;
constexpr int64_t kIpPollIntervalMs = 200;

int64_t SteadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void SplitCtrlPath(const std::string& ctrl_path,
                   std::string* dir_out,
                   std::string* name_out) {
  size_t slash = ctrl_path.find_last_of('/');
  if (slash == std::string::npos) {
    *dir_out = ".";
    *name_out = ctrl_path;
  } else {
    *dir_out = (slash == 0) ? "/" : ctrl_path.substr(0, slash);
    *name_out = ctrl_path.substr(slash + 1);
  }
}

std::string BuildWpaConnectCommand(const WifiP2pConnectConfig& config,
                                   bool authorize_only = false) {
  std::string cmd = "P2P_CONNECT " + config.peer_address + " ";
  switch (config.wps_method) {
    case WifiP2pWpsMethod::kPbc:
      cmd += "pbc";
      break;
    case WifiP2pWpsMethod::kDisplay:
      cmd +=
          (config.pin.empty() ? "pin" : config.pin) + std::string(" display");
      break;
    case WifiP2pWpsMethod::kKeypad:
      cmd += config.pin + " keypad";
      break;
  }
  if (!authorize_only && config.join_existing_group) {
    cmd += " join";
  } else if (config.group_owner_intent >= 0 &&
             config.group_owner_intent <= 15) {
    cmd += " go_intent=" + std::to_string(config.group_owner_intent);
  }
  if (authorize_only) {
    cmd += " auth";
  }
  return cmd;
}

}  // namespace

class LinuxWifiP2pManager::EventDispatcher final : public Dispatcher {
 public:
  EventDispatcher(LinuxWifiP2pManager* owner,
                  WpaCtrlChannel* channel,
                  bool is_group_channel)
      : owner_(owner), channel_(channel), is_group_channel_(is_group_channel) {}

  int32_t GetDescriptor() override {
    return channel_ ? channel_->GetEventFd() : -1;
  }

  bool IsDescriptorClosed() override {
    return !channel_ || channel_->GetEventFd() < 0;
  }

  uint32_t GetRequestedEvents() override { return DE_READ | DE_CLOSE; }

  void OnEvent(uint32_t /*events*/, int32_t /*error*/) override {
    if (owner_ && channel_) {
      owner_->HandleEventReadable(channel_, is_group_channel_);
    }
  }

 private:
  LinuxWifiP2pManager* owner_;
  WpaCtrlChannel* channel_;
  bool is_group_channel_;
};

LinuxWifiP2pManager::LinuxWifiP2pManager(
    const WifiP2pConfig& config,
    std::unique_ptr<WpaCtrlChannelFactory> channel_factory,
    std::unique_ptr<IpConfigurator> ip_configurator)
    : config_(config),
      channel_factory_(channel_factory ? std::move(channel_factory)
                                       : CreateDefaultWpaCtrlChannelFactory()),
      ip_configurator_(ip_configurator ? std::move(ip_configurator)
                                       : CreateDefaultIpConfigurator()),
      callback_gate_(std::make_shared<CallbackGate>()) {
  std::string default_dir;
  SplitCtrlPath(config_.ctrl_path, &default_dir, &primary_ifname_);
  ctrl_dir_ = config_.ctrl_dir.empty() ? default_dir : config_.ctrl_dir;
}

LinuxWifiP2pManager::~LinuxWifiP2pManager() {
  Shutdown();
}

status_t LinuxWifiP2pManager::Initialize() {
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ != WifiP2pState::kUninitialized) {
      return ALREADY_EXISTS;
    }
    if (config_.ctrl_path.empty()) {
      return BAD_VALUE;
    }
  }

  {
    std::lock_guard<std::mutex> cb_lock(callback_gate_->mutex);
    callback_gate_->active = true;
  }
  alive_token_ = std::make_shared<AliveToken>();

  auto channel = channel_factory_->CreateChannel();
  status_t st = channel->Open(config_.ctrl_path);
  if (st != OK) {
    alive_token_.reset();
    return st;
  }

  std::string ping_reply;
  st = channel->Request("PING", &ping_reply);
  if (st != OK || ping_reply.find("PONG") == std::string::npos) {
    AVE_LOG(LS_ERROR) << "wpa_supplicant PING failed on " << config_.ctrl_path
                      << " reply=" << ping_reply;
    channel->Close();
    alive_token_.reset();
    return (st != OK) ? st : FAILED_TRANSACTION;
  }

  std::string status_reply;
  WpaStatusInfo status_info;
  if (channel->Request("STATUS", &status_reply) == OK) {
    status_info = ParseWpaStatusResponse(status_reply);
  }

  // Ensure WPS config_methods advertises Push Button (PBC) so peers such as
  // Android Miracast Sources connect via PBC instead of prompting for a PIN.
  std::string cm_reply;
  if (channel->Request("GET config_methods", &cm_reply) != OK ||
      cm_reply.find("push_button") == std::string::npos) {
    std::string set_cm_reply;
    status_t cm_st = channel->Request(
        "SET config_methods virtual_push_button virtual_display keypad",
        &set_cm_reply);
    if (cm_st != OK) {
      AVE_LOG(LS_WARNING) << "Failed to set wpa_supplicant config_methods: "
                          << set_cm_reply;
    }
  }

  auto factory = CreateDefaultTaskRunnerFactory();
  cmd_runner_ = std::make_unique<TaskRunner>(factory->CreateTaskRunner(
      "p2p_wpa_cmd", TaskRunnerFactory::Priority::NORMAL));

  if (config_.event_thread) {
    event_thread_ = config_.event_thread;
  } else {
    owned_event_thread_ = std::make_unique<SocketThread>();
    owned_event_thread_->Start();
    event_thread_ = owned_event_thread_.get();
  }

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    ++lifecycle_epoch_;
    ++connection_generation_;
    ResetConnectionContextLocked();
    peers_.clear();
    discovering_ = false;
    listening_ = false;
    local_device_ = WifiP2pLocalDevice{};
    local_device_.device_address = !status_info.p2p_device_address.empty()
                                       ? status_info.p2p_device_address
                                       : status_info.address;
    configured_wfd_ids_.clear();
    main_channel_ = std::move(channel);
    state_ = WifiP2pState::kIdle;
  }

  auto register_fn = [this]() {
    main_dispatcher_ = std::make_unique<EventDispatcher>(
        this, main_channel_.get(), /*is_group_channel=*/false);
    if (main_dispatcher_->GetDescriptor() >= 0) {
      event_thread_->socket_server()->Add(main_dispatcher_.get());
    }
  };
  if (event_thread_->IsCurrent()) {
    register_fn();
  } else {
    event_thread_->Invoke(register_fn);
  }

  AVE_LOG(LS_INFO) << "LinuxWifiP2pManager initialized on " << config_.ctrl_path
                   << " dev_addr=" << local_device_.device_address;
  return OK;
}

void LinuxWifiP2pManager::Shutdown() {
  {
    std::lock_guard<std::mutex> cb_lock(callback_gate_->mutex);
    callback_gate_->active = false;
  }

  if (alive_token_) {
    alive_token_->alive.store(false);
  }

  std::optional<WifiP2pGroup> group_to_remove;
  bool was_discovering = false;
  bool was_connecting = false;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized && !event_thread_ &&
        !cmd_runner_) {
      return;
    }
    group_to_remove = current_group_;
    was_discovering = discovering_;
    was_connecting = (state_ == WifiP2pState::kConnecting);
    ++lifecycle_epoch_;
    ++connection_generation_;
    state_ = WifiP2pState::kUninitialized;
    discovering_ = false;
    listening_ = false;
    peers_.clear();
    pending_inbound_request_.reset();
    ResetConnectionContextLocked();
  }

  if (event_thread_) {
    auto unregister_fn = [this]() {
      DetachGroupMonitorOnLoop();
      if (main_dispatcher_) {
        event_thread_->socket_server()->Remove(main_dispatcher_.get());
        main_dispatcher_.reset();
      }
    };
    if (event_thread_->IsCurrent()) {
      unregister_fn();
    } else {
      event_thread_->Invoke(unregister_fn);
    }
  }

  if (cmd_runner_) {
    if (!cmd_runner_->IsCurrent()) {
      cmd_runner_->PostTaskAndWait([this, group_to_remove, was_discovering,
                                    was_connecting]() {
        ip_configurator_->Cleanup();
        if (main_channel_) {
          std::string reply;
          if (was_connecting) {
            main_channel_->Request("P2P_CANCEL", &reply);
          }
          if (group_to_remove && !group_to_remove->interface_name.empty()) {
            main_channel_->Request(
                "P2P_GROUP_REMOVE " + group_to_remove->interface_name, &reply);
          }
          if (was_discovering) {
            main_channel_->Request("P2P_STOP_FIND", &reply);
          }
        }
      });
    }
    cmd_runner_.reset();
  } else {
    ip_configurator_->Cleanup();
  }

  if (main_channel_) {
    main_channel_->Close();
    main_channel_.reset();
  }

  if (owned_event_thread_) {
    if (!owned_event_thread_->IsCurrent()) {
      owned_event_thread_->Stop();
    }
    owned_event_thread_.reset();
  }
  event_thread_ = nullptr;

  if (config_.callback_runner && !config_.callback_runner->IsCurrent()) {
    // Drain any previously queued callback closures (they will see
    // callback_gate_->active == false and no-op).
    config_.callback_runner->PostTaskAndWait([]() {});
  }
}

void LinuxWifiP2pManager::SetObserver(WifiP2pObserver* observer) {
  std::lock_guard<std::mutex> cb_lock(callback_gate_->mutex);
  callback_gate_->observer = observer;
}

void LinuxWifiP2pManager::NotifyObserver(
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
    gate->active_callback_tid = std::this_thread::get_id();
    fn(gate->observer);
    gate->active_callback_tid = std::thread::id{};
  };

  if (config_.callback_runner) {
    config_.callback_runner->PostTask(std::move(dispatch));
  } else {
    dispatch();
  }
}

status_t LinuxWifiP2pManager::SetDeviceName(const std::string& name) {
  if (name.empty() || name.size() > 32) {
    return BAD_VALUE;
  }
  for (char c : name) {
    if (c == '\n' || c == '\r' || c == '\0') {
      return BAD_VALUE;
    }
  }

  uint64_t epoch = 0;
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    epoch = lifecycle_epoch_;
    ch = main_channel_.get();
  }

  auto token = alive_token_;
  cmd_runner_->PostTask([this, token, epoch, ch, name]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    status_t st = ch->Request("SET device_name " + name, &reply);
    event_thread_->PostTask([this, token, epoch, name, st]() {
      if (!token || !token->alive.load()) {
        return;
      }
      WifiP2pLocalDevice snapshot;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch ||
            state_ == WifiP2pState::kUninitialized) {
          return;
        }
        if (st == OK) {
          local_device_.device_name = name;
          snapshot = local_device_;
        }
      }
      if (st != OK) {
        NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
      } else {
        NotifyObserver([snapshot](WifiP2pObserver* obs) {
          obs->OnLocalDeviceChanged(snapshot);
        });
      }
    });
  });
  return OK;
}

status_t LinuxWifiP2pManager::SetWfdSubelements(
    const std::vector<uint8_t>& data) {
  std::vector<WfdSubelementEntry> entries;
  status_t parse_st = ParseWfdSubelements(data, &entries);
  if (parse_st != OK) {
    return parse_st;
  }

  uint64_t epoch = 0;
  WpaCtrlChannel* ch = nullptr;
  std::set<uint8_t> prev_ids;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    epoch = lifecycle_epoch_;
    ch = main_channel_.get();
    prev_ids = configured_wfd_ids_;
  }

  auto token = alive_token_;
  cmd_runner_->PostTask([this, token, epoch, ch, data,
                         entries = std::move(entries), prev_ids]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    status_t final_st = OK;
    std::set<uint8_t> new_ids;

    if (entries.empty()) {
      for (uint8_t id : prev_ids) {
        ch->Request("WFD_SUBELEM_SET " + std::to_string(id) + " ", &reply);
      }
      final_st = ch->Request("SET wifi_display 0", &reply);
    } else {
      final_st = ch->Request("SET wifi_display 1", &reply);
      if (final_st == OK) {
        for (const auto& entry : entries) {
          new_ids.insert(entry.id);
          std::string cmd = "WFD_SUBELEM_SET " + std::to_string(entry.id) +
                            " " + FormatWpaSubelementValueHex(entry);
          status_t st = ch->Request(cmd, &reply);
          if (st != OK) {
            final_st = st;
            break;
          }
        }
        if (final_st == OK) {
          for (uint8_t old_id : prev_ids) {
            if (new_ids.count(old_id) == 0) {
              ch->Request("WFD_SUBELEM_SET " + std::to_string(old_id) + " ",
                          &reply);
            }
          }
        }
      }
    }

    event_thread_->PostTask([this, token, epoch, data, new_ids, final_st]() {
      if (!token || !token->alive.load()) {
        return;
      }
      WifiP2pLocalDevice snapshot;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch ||
            state_ == WifiP2pState::kUninitialized) {
          return;
        }
        if (final_st == OK) {
          local_device_.wfd_subelements = data;
          configured_wfd_ids_ = new_ids;
          snapshot = local_device_;
        }
      }
      if (final_st != OK) {
        NotifyObserver(
            [final_st](WifiP2pObserver* obs) { obs->OnError(final_st); });
      } else {
        NotifyObserver([snapshot](WifiP2pObserver* obs) {
          obs->OnLocalDeviceChanged(snapshot);
        });
      }
    });
  });

  return OK;
}

std::vector<uint8_t> LinuxWifiP2pManager::GetWfdSubelements() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return local_device_.wfd_subelements;
}

status_t LinuxWifiP2pManager::StartDiscovery() {
  uint64_t epoch = 0;
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    epoch = lifecycle_epoch_;
    ch = main_channel_.get();
  }

  auto token = alive_token_;
  cmd_runner_->PostTask([this, token, epoch, ch]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    status_t st = ch->Request("P2P_FIND", &reply);
    event_thread_->PostTask([this, token, epoch, st]() {
      if (!token || !token->alive.load()) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch ||
            state_ == WifiP2pState::kUninitialized) {
          return;
        }
        if (st == OK) {
          discovering_ = true;
          listening_ = false;
        }
      }
      if (st != OK) {
        NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
      } else {
        NotifyObserver(
            [](WifiP2pObserver* obs) { obs->OnDiscoveryStateChanged(true); });
      }
    });
  });
  return OK;
}

status_t LinuxWifiP2pManager::StopDiscovery() {
  uint64_t epoch = 0;
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    epoch = lifecycle_epoch_;
    ch = main_channel_.get();
  }

  auto token = alive_token_;
  cmd_runner_->PostTask([this, token, epoch, ch]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    status_t st = ch->Request("P2P_STOP_FIND", &reply);
    event_thread_->PostTask([this, token, epoch, st]() {
      if (!token || !token->alive.load()) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch ||
            state_ == WifiP2pState::kUninitialized) {
          return;
        }
        if (st == OK) {
          discovering_ = false;
          listening_ = false;
        }
      }
      if (st != OK) {
        NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
      } else {
        NotifyObserver(
            [](WifiP2pObserver* obs) { obs->OnDiscoveryStateChanged(false); });
      }
    });
  });
  return OK;
}

status_t LinuxWifiP2pManager::StartListen() {
  uint64_t epoch = 0;
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    epoch = lifecycle_epoch_;
    ch = main_channel_.get();
  }

  auto token = alive_token_;
  cmd_runner_->PostTask([this, token, epoch, ch]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    status_t st = ch->Request("P2P_LISTEN", &reply);
    event_thread_->PostTask([this, token, epoch, st]() {
      if (!token || !token->alive.load()) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch ||
            state_ == WifiP2pState::kUninitialized) {
          return;
        }
        if (st == OK) {
          listening_ = true;
          discovering_ = false;
        }
      }
      if (st != OK) {
        NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
      } else {
        NotifyObserver(
            [](WifiP2pObserver* obs) { obs->OnListenStateChanged(true); });
      }
    });
  });
  return OK;
}

status_t LinuxWifiP2pManager::StopListen() {
  uint64_t epoch = 0;
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    epoch = lifecycle_epoch_;
    ch = main_channel_.get();
  }

  auto token = alive_token_;
  cmd_runner_->PostTask([this, token, epoch, ch]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    status_t st = ch->Request("P2P_STOP_FIND", &reply);
    event_thread_->PostTask([this, token, epoch, st]() {
      if (!token || !token->alive.load()) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch ||
            state_ == WifiP2pState::kUninitialized) {
          return;
        }
        if (st == OK) {
          listening_ = false;
          discovering_ = false;
        }
      }
      if (st != OK) {
        NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
      } else {
        NotifyObserver(
            [](WifiP2pObserver* obs) { obs->OnListenStateChanged(false); });
      }
    });
  });
  return OK;
}

status_t LinuxWifiP2pManager::Connect(const WifiP2pConnectConfig& config) {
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

  WifiP2pConnectConfig norm_cfg = config;
  norm_cfg.peer_address = norm_mac;

  uint64_t epoch = 0;
  uint64_t gen = 0;
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    if (state_ != WifiP2pState::kIdle) {
      return ALREADY_EXISTS;
    }

    state_ = WifiP2pState::kConnecting;
    epoch = lifecycle_epoch_;
    gen = ++connection_generation_;
    ResetConnectionContextLocked();
    target_peer_dev_addr_ = norm_mac;
    auto it = peers_.find(norm_mac);
    if (it != peers_.end() && !it->second.interface_address.empty()) {
      target_peer_iface_addr_ = it->second.interface_address;
    }
    pending_inbound_request_.reset();
    ch = main_channel_.get();
  }

  auto token = alive_token_;
  event_thread_->PostTask([this, token, gen]() {
    if (token && token->alive.load()) {
      StartConnectTimerOnLoop(gen);
    }
  });

  std::string cmd = BuildWpaConnectCommand(norm_cfg);
  AVE_LOG(LS_INFO) << "LinuxWifiP2pManager: sending '" << cmd << "'";
  cmd_runner_->PostTask([this, token, epoch, gen, ch, cmd]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    status_t st = ch->Request(cmd, &reply);
    if (st != OK) {
      AVE_LOG(LS_ERROR) << "LinuxWifiP2pManager: '" << cmd
                        << "' failed status=" << StatusToString(st)
                        << " reply='" << reply << "'";
      event_thread_->PostTask([this, token, epoch, gen, st]() {
        if (!token || !token->alive.load()) {
          return;
        }
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          if (lifecycle_epoch_ != epoch || connection_generation_ != gen ||
              state_ != WifiP2pState::kConnecting) {
            return;
          }
          ++connection_generation_;
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
        }
        NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
      });
    }
  });

  return OK;
}

status_t LinuxWifiP2pManager::AcceptConnection(const std::string& peer_address,
                                               const std::string& pin) {
  std::string norm_mac;
  if (!NormalizeMacAddress(peer_address, &norm_mac)) {
    return BAD_VALUE;
  }

  WifiP2pConnectConfig cfg;
  cfg.peer_address = norm_mac;
  cfg.wps_method = WifiP2pWpsMethod::kPbc;
  cfg.pin = pin;

  bool authorize_only = false;
  bool switch_to_listen = false;
  uint64_t epoch = 0;
  uint64_t gen = 0;
  WpaCtrlChannel* ch = nullptr;

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    if (pending_inbound_request_ &&
        pending_inbound_request_->peer_address == norm_mac) {
      cfg.wps_method = pending_inbound_request_->wps_method;
      if (cfg.pin.empty() && !pending_inbound_request_->pin.empty()) {
        cfg.pin = pending_inbound_request_->pin;
      }
      authorize_only = pending_inbound_is_prov_disc_;
    } else if (!pin.empty()) {
      cfg.wps_method = WifiP2pWpsMethod::kKeypad;
    }

    if (authorize_only) {
      if (state_ != WifiP2pState::kIdle) {
        return ALREADY_EXISTS;
      }
      state_ = WifiP2pState::kConnecting;
      connecting_via_auth_ = true;
      epoch = lifecycle_epoch_;
      gen = ++connection_generation_;
      ResetConnectionContextLocked();
      target_peer_dev_addr_ = norm_mac;
      auto it = peers_.find(norm_mac);
      if (it != peers_.end() && !it->second.interface_address.empty()) {
        target_peer_iface_addr_ = it->second.interface_address;
      }
      pending_inbound_request_.reset();
      pending_inbound_is_prov_disc_ = false;
      switch_to_listen = discovering_ || !listening_;
      ch = main_channel_.get();
    }
  }

  if (!authorize_only) {
    return Connect(cfg);
  }

  auto token = alive_token_;
  event_thread_->PostTask([this, token, gen]() {
    if (token && token->alive.load()) {
      StartConnectTimerOnLoop(gen);
    }
  });

  // Pre-authorize the peer without stopping P2P listen so we stay on our
  // listen channel to accept the peer's imminent GO Negotiation Request.
  std::string cmd = BuildWpaConnectCommand(cfg, /*authorize_only=*/true);
  AVE_LOG(LS_INFO) << "LinuxWifiP2pManager: sending '" << cmd << "'";
  cmd_runner_->PostTask([this, token, epoch, gen, ch, cmd, switch_to_listen]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    status_t st = ch->Request(cmd, &reply);
    if (st == OK && switch_to_listen) {
      std::string listen_reply;
      ch->Request("P2P_LISTEN", &listen_reply);
    }
    if (st != OK) {
      AVE_LOG(LS_ERROR) << "LinuxWifiP2pManager: '" << cmd
                        << "' failed status=" << StatusToString(st)
                        << " reply='" << reply << "'";
      event_thread_->PostTask([this, token, epoch, gen, st]() {
        if (!token || !token->alive.load()) {
          return;
        }
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          if (lifecycle_epoch_ != epoch || connection_generation_ != gen ||
              state_ != WifiP2pState::kConnecting) {
            return;
          }
          ++connection_generation_;
          connecting_via_auth_ = false;
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
        }
        NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
      });
    }
  });

  return OK;
}

status_t LinuxWifiP2pManager::CancelConnect() {
  uint64_t epoch = 0;
  uint64_t gen = 0;
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    if (state_ != WifiP2pState::kConnecting) {
      return INVALID_OPERATION;
    }
    state_ = WifiP2pState::kDisconnecting;
    epoch = lifecycle_epoch_;
    gen = ++connection_generation_;
    ch = main_channel_.get();
  }

  auto token = alive_token_;
  cmd_runner_->PostTask([this, token, epoch, gen, ch]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    ch->Request("P2P_CANCEL", &reply);
    event_thread_->PostTask([this, token, epoch, gen]() {
      if (!token || !token->alive.load()) {
        return;
      }
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch || connection_generation_ != gen) {
          return;
        }
        ResetConnectionContextLocked();
        state_ = WifiP2pState::kIdle;
      }
      NotifyObserver([](WifiP2pObserver* obs) { obs->OnDisconnected(); });
    });
  });
  return OK;
}

status_t LinuxWifiP2pManager::Disconnect() {
  uint64_t epoch = 0;
  uint64_t gen = 0;
  std::string group_ifname;
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (state_ == WifiP2pState::kUninitialized) {
      return NO_INIT;
    }
    if (state_ == WifiP2pState::kConnecting) {
      // Delegate active pre-group negotiation to CancelConnect.
    } else if (state_ != WifiP2pState::kGroupFormed &&
               state_ != WifiP2pState::kConnected) {
      return INVALID_OPERATION;
    } else {
      state_ = WifiP2pState::kDisconnecting;
      epoch = lifecycle_epoch_;
      gen = ++connection_generation_;
      group_ifname = current_group_ ? current_group_->interface_name : "";
      ch = main_channel_.get();
    }
  }
  if (ch == nullptr) {
    return CancelConnect();
  }

  auto token = alive_token_;
  event_thread_->PostTask([this, token]() {
    if (token && token->alive.load()) {
      DetachGroupMonitorOnLoop();
    }
  });

  cmd_runner_->PostTask([this, token, epoch, gen, ch, group_ifname]() {
    if (!token || !token->alive.load()) {
      return;
    }
    ip_configurator_->Cleanup();
    if (!group_ifname.empty()) {
      std::string reply;
      ch->Request("P2P_GROUP_REMOVE " + group_ifname, &reply);
    }
    event_thread_->PostTask([this, token, epoch, gen]() {
      if (!token || !token->alive.load()) {
        return;
      }
      bool should_notify = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch) {
          return;
        }
        if (state_ == WifiP2pState::kDisconnecting &&
            connection_generation_ == gen) {
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
          should_notify = true;
        }
      }
      if (should_notify) {
        NotifyObserver([](WifiP2pObserver* obs) { obs->OnDisconnected(); });
      }
    });
  });

  return OK;
}

std::vector<WifiP2pPeer> LinuxWifiP2pManager::GetPeers() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  std::vector<WifiP2pPeer> result;
  result.reserve(peers_.size());
  for (const auto& [addr, peer] : peers_) {
    result.push_back(peer);
  }
  return result;
}

WifiP2pLocalDevice LinuxWifiP2pManager::GetLocalDevice() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return local_device_;
}

WifiP2pState LinuxWifiP2pManager::GetState() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return state_;
}

bool LinuxWifiP2pManager::IsDiscovering() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return discovering_;
}

bool LinuxWifiP2pManager::IsListening() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return listening_;
}

std::optional<WifiP2pGroup> LinuxWifiP2pManager::GetCurrentGroup() const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return current_group_;
}

std::optional<WifiP2pConnection> LinuxWifiP2pManager::GetCurrentConnection()
    const {
  std::lock_guard<std::mutex> lock(state_mutex_);
  return current_connection_;
}

void LinuxWifiP2pManager::ResetConnectionContextLocked() {
  connecting_via_auth_ = false;
  target_peer_dev_addr_.clear();
  target_peer_iface_addr_.clear();
  connected_sta_macs_.clear();
  hinted_sta_ip_.clear();
  current_group_.reset();
  current_connection_.reset();
}

void LinuxWifiP2pManager::HandleEventReadable(WpaCtrlChannel* channel,
                                              bool is_group_channel) {
  std::string raw;
  bool fatal = false;
  while (channel->ReceiveEvent(&raw, &fatal)) {
    WpaParsedEvent ev = ParseWpaEvent(raw);
    if (ev.type != WpaEventType::kDeviceFound &&
        ev.type != WpaEventType::kUnknown) {
      AVE_LOG(LS_INFO) << "wpa_event(" << (is_group_channel ? "group" : "main")
                       << "): " << raw;
    } else if (raw.find("P2P-") != std::string::npos &&
               ev.type == WpaEventType::kUnknown) {
      AVE_LOG(LS_INFO) << "wpa_event_unparsed("
                       << (is_group_channel ? "group" : "main") << "): " << raw;
    }
    ProcessParsedEventOnLoop(ev);
  }
  if (fatal) {
    if (is_group_channel) {
      DetachGroupMonitorOnLoop();
    } else {
      HandleChannelBrokenOnLoop();
    }
  }
}

void LinuxWifiP2pManager::HandleChannelBrokenOnLoop() {
  AVE_LOG(LS_ERROR) << "wpa_supplicant control channel broken";
  DetachGroupMonitorOnLoop();
  if (main_dispatcher_) {
    event_thread_->socket_server()->Remove(main_dispatcher_.get());
    main_dispatcher_.reset();
  }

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

  auto token = alive_token_;
  if (cmd_runner_) {
    cmd_runner_->PostTask([this, token]() {
      if (token && token->alive.load()) {
        ip_configurator_->Cleanup();
      }
    });
  }

  NotifyObserver([](WifiP2pObserver* obs) { obs->OnError(DEAD_OBJECT); });
  if (was_active) {
    NotifyObserver([](WifiP2pObserver* obs) { obs->OnDisconnected(); });
  }
}

void LinuxWifiP2pManager::AttachGroupMonitorOnLoop(
    const std::string& group_ifname) {
  DetachGroupMonitorOnLoop();
  if (group_ifname.empty() || group_ifname == primary_ifname_) {
    return;
  }
  std::string group_socket = ctrl_dir_ + "/" + group_ifname;
  auto ch = channel_factory_->CreateChannel();
  if (ch->OpenEventOnly(group_socket) != OK) {
    // Some supplicant deployments route group events to the parent socket; not
    // fatal if no separate group control socket exists.
    return;
  }
  group_channel_ = std::move(ch);
  group_dispatcher_ = std::make_unique<EventDispatcher>(
      this, group_channel_.get(), /*is_group_channel=*/true);
  if (group_dispatcher_->GetDescriptor() >= 0) {
    event_thread_->socket_server()->Add(group_dispatcher_.get());
  }
}

void LinuxWifiP2pManager::DetachGroupMonitorOnLoop() {
  if (group_dispatcher_) {
    event_thread_->socket_server()->Remove(group_dispatcher_.get());
    group_dispatcher_.reset();
  }
  if (group_channel_) {
    group_channel_->Close();
    group_channel_.reset();
  }
}

void LinuxWifiP2pManager::RefreshPeerDetailsAsync(
    const std::string& device_address,
    uint64_t epoch) {
  WpaCtrlChannel* ch = nullptr;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (lifecycle_epoch_ != epoch || !main_channel_) {
      return;
    }
    ch = main_channel_.get();
  }
  auto token = alive_token_;
  cmd_runner_->PostTask([this, token, epoch, ch, device_address]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string reply;
    if (ch->Request("P2P_PEER " + device_address, &reply) != OK) {
      return;
    }
    WpaPeerDetail detail;
    if (!ParseWpaPeerResponse(reply, &detail)) {
      return;
    }
    event_thread_->PostTask([this, token, epoch, detail = std::move(detail)]() {
      if (!token || !token->alive.load()) {
        return;
      }
      std::vector<WifiP2pPeer> snapshot;
      bool updated = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (lifecycle_epoch_ != epoch) {
          return;
        }
        auto it = peers_.find(detail.device_address);
        if (it == peers_.end()) {
          return;
        }
        if (!detail.intended_address.empty() &&
            it->second.interface_address != detail.intended_address) {
          it->second.interface_address = detail.intended_address;
          if (target_peer_dev_addr_ == detail.device_address &&
              target_peer_iface_addr_.empty()) {
            target_peer_iface_addr_ = detail.intended_address;
          }
          updated = true;
        }
        if (!detail.wfd_subelements.empty() &&
            it->second.wfd_subelements != detail.wfd_subelements) {
          it->second.wfd_subelements = detail.wfd_subelements;
          updated = true;
        }
        if (!detail.device_name.empty() &&
            it->second.device_name != detail.device_name) {
          it->second.device_name = detail.device_name;
          updated = true;
        }
        if (updated) {
          snapshot.reserve(peers_.size());
          for (const auto& [k, p] : peers_) {
            snapshot.push_back(p);
          }
        }
      }
      if (updated) {
        NotifyObserver([snapshot](WifiP2pObserver* obs) {
          obs->OnPeersChanged(snapshot);
        });
      }
    });
  });
}

void LinuxWifiP2pManager::ProcessParsedEventOnLoop(const WpaParsedEvent& ev) {
  switch (ev.type) {
    case WpaEventType::kDeviceFound: {
      if (ev.peer.device_address.empty()) {
        return;
      }
      std::vector<WifiP2pPeer> snapshot;
      uint64_t epoch = 0;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ == WifiP2pState::kUninitialized) {
          return;
        }
        epoch = lifecycle_epoch_;
        auto& existing = peers_[ev.peer.device_address];
        existing.device_address = ev.peer.device_address;
        if (!ev.peer.interface_address.empty()) {
          existing.interface_address = ev.peer.interface_address;
        }
        if (!ev.peer.device_name.empty()) {
          existing.device_name = ev.peer.device_name;
        }
        existing.config_methods = ev.peer.config_methods;
        existing.device_capability = ev.peer.device_capability;
        existing.group_capability = ev.peer.group_capability;
        if (!ev.peer.wfd_subelements.empty()) {
          existing.wfd_subelements = ev.peer.wfd_subelements;
        }
        snapshot.reserve(peers_.size());
        for (const auto& [k, p] : peers_) {
          snapshot.push_back(p);
        }
      }
      NotifyObserver(
          [snapshot](WifiP2pObserver* obs) { obs->OnPeersChanged(snapshot); });
      RefreshPeerDetailsAsync(ev.peer.device_address, epoch);
      break;
    }

    case WpaEventType::kDeviceLost: {
      if (ev.peer_address.empty()) {
        return;
      }
      std::vector<WifiP2pPeer> snapshot;
      bool erased = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ == WifiP2pState::kUninitialized) {
          return;
        }
        erased = (peers_.erase(ev.peer_address) > 0);
        if (erased) {
          snapshot.reserve(peers_.size());
          for (const auto& [k, p] : peers_) {
            snapshot.push_back(p);
          }
        }
      }
      if (erased) {
        NotifyObserver([snapshot](WifiP2pObserver* obs) {
          obs->OnPeersChanged(snapshot);
        });
      }
      break;
    }

    case WpaEventType::kFindStopped: {
      bool was_discovering = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        was_discovering = discovering_;
        discovering_ = false;
      }
      if (was_discovering) {
        NotifyObserver(
            [](WifiP2pObserver* obs) { obs->OnDiscoveryStateChanged(false); });
      }
      break;
    }

    case WpaEventType::kProvDiscPbcReq:
    case WpaEventType::kProvDiscShowPin:
    case WpaEventType::kProvDiscEnterPin:
    case WpaEventType::kGoNegRequest: {
      if (ev.peer_address.empty()) {
        return;
      }
      WifiP2pConnectionRequest req;
      bool should_emit = false;
      std::string fallback_active_cmd;
      WpaCtrlChannel* fallback_ch = nullptr;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        // If we pre-authorized on Provision Discovery and the peer still
        // triggers a deferred GO-NEG-REQUEST, complete it actively once.
        if (state_ == WifiP2pState::kConnecting && connecting_via_auth_ &&
            ev.type == WpaEventType::kGoNegRequest &&
            target_peer_dev_addr_ == ev.peer_address) {
          connecting_via_auth_ = false;
          WifiP2pConnectConfig active_cfg;
          active_cfg.peer_address = ev.peer_address;
          active_cfg.wps_method = ev.wps_method;
          active_cfg.pin = ev.pin;
          fallback_active_cmd =
              BuildWpaConnectCommand(active_cfg, /*authorize_only=*/false);
          fallback_ch = main_channel_.get();
        } else if (state_ != WifiP2pState::kIdle) {
          return;
        } else {
          req.peer_address = ev.peer_address;
          req.peer_name = ev.peer_name;
          if (req.peer_name.empty()) {
            auto it = peers_.find(ev.peer_address);
            if (it != peers_.end()) {
              req.peer_name = it->second.device_name;
            }
          }
          req.wps_method = ev.wps_method;
          req.pin = ev.pin;
          req.group_owner_intent = ev.go_intent;

          const bool is_prov_disc = (ev.type != WpaEventType::kGoNegRequest);
          int64_t now = SteadyNowMs();
          if (pending_inbound_request_ &&
              pending_inbound_request_->peer_address == req.peer_address &&
              (now - pending_inbound_timestamp_ms_) < kInboundDedupWindowMs &&
              (req.pin.empty() || pending_inbound_request_->pin == req.pin)) {
            // Preserve earlier PIN if GO-NEG-REQUEST follows
            // PROV-DISC-SHOW-PIN.
            if (!pending_inbound_request_->pin.empty() && req.pin.empty()) {
              req.pin = pending_inbound_request_->pin;
              req.wps_method = pending_inbound_request_->wps_method;
            }
            pending_inbound_request_ = req;
            pending_inbound_is_prov_disc_ = is_prov_disc;
            should_emit = false;
          } else {
            pending_inbound_request_ = req;
            pending_inbound_is_prov_disc_ = is_prov_disc;
            pending_inbound_timestamp_ms_ = now;
            should_emit = true;
          }
        }
      }
      if (!fallback_active_cmd.empty() && fallback_ch) {
        auto token = alive_token_;
        AVE_LOG(LS_INFO) << "LinuxWifiP2pManager: completing GO-NEG via '"
                         << fallback_active_cmd << "'";
        cmd_runner_->PostTask([token, fallback_ch, fallback_active_cmd]() {
          if (!token || !token->alive.load()) {
            return;
          }
          std::string reply;
          fallback_ch->Request(fallback_active_cmd, &reply);
        });
      }
      if (should_emit) {
        NotifyObserver(
            [req](WifiP2pObserver* obs) { obs->OnConnectionRequested(req); });
      }
      break;
    }

    case WpaEventType::kGoNegSuccess: {
      std::lock_guard<std::mutex> lock(state_mutex_);
      if (state_ == WifiP2pState::kConnecting ||
          state_ == WifiP2pState::kIdle) {
        if (!ev.peer_address.empty()) {
          target_peer_dev_addr_ = ev.peer_address;
        }
        if (!ev.peer_interface_address.empty()) {
          target_peer_iface_addr_ = ev.peer_interface_address;
        }
      }
      break;
    }

    case WpaEventType::kProvDiscFailure:
    case WpaEventType::kGoNegFailure:
    case WpaEventType::kGroupFormationFailure: {
      bool failed_connecting = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ == WifiP2pState::kConnecting) {
          ++connection_generation_;
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
          failed_connecting = true;
        }
      }
      if (failed_connecting) {
        NotifyObserver(
            [](WifiP2pObserver* obs) { obs->OnError(FAILED_TRANSACTION); });
      }
      break;
    }

    case WpaEventType::kGroupStarted: {
      WifiP2pGroup group;
      uint64_t gen = 0;
      uint64_t epoch = 0;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ == WifiP2pState::kUninitialized ||
            state_ == WifiP2pState::kDisconnecting) {
          return;
        }
        discovering_ = false;
        listening_ = false;
        group.interface_name = ev.group_interface;
        group.role = ev.role;
        group.ssid = ev.ssid;
        group.frequency_mhz = ev.frequency_mhz;
        group.local_interface_address =
            ip_configurator_->GetInterfaceMacAddress(ev.group_interface);
        group.group_owner_address = ev.go_device_address;
        if (group.role == WifiP2pGroupRole::kClient &&
            target_peer_dev_addr_.empty() && !ev.go_device_address.empty()) {
          target_peer_dev_addr_ = ev.go_device_address;
        }

        current_group_ = group;
        current_connection_.reset();
        state_ = WifiP2pState::kGroupFormed;
        gen = ++connection_generation_;
        epoch = lifecycle_epoch_;
      }

      AttachGroupMonitorOnLoop(group.interface_name);
      NotifyObserver(
          [group](WifiP2pObserver* obs) { obs->OnGroupStarted(group); });

      auto token = alive_token_;
      cmd_runner_->PostTask([this, token, epoch, gen, group]() {
        if (!token || !token->alive.load()) {
          return;
        }
        status_t st = OK;
        if (group.role == WifiP2pGroupRole::kOwner) {
          GoIpConfig go_cfg;
          go_cfg.interface_name = group.interface_name;
          go_cfg.local_ip = config_.go_ip;
          go_cfg.prefix_len = config_.go_prefix_len;
          go_cfg.dhcp_range_start = config_.dhcp_range_start;
          go_cfg.dhcp_range_end = config_.dhcp_range_end;
          st = ip_configurator_->StartGroupOwner(go_cfg);
        } else {
          st = ip_configurator_->StartGroupClient(group.interface_name);
        }

        event_thread_->PostTask([this, token, epoch, gen, st]() {
          if (!token || !token->alive.load()) {
            return;
          }
          {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (lifecycle_epoch_ != epoch || connection_generation_ != gen ||
                state_ != WifiP2pState::kGroupFormed) {
              return;
            }
          }
          if (st != OK) {
            NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
            Disconnect();
            return;
          }
          StartIpConfigPollingOnLoop(gen);
        });
      });
      break;
    }

    case WpaEventType::kApStaConnected: {
      uint64_t gen = 0;
      bool poll_now = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ != WifiP2pState::kGroupFormed &&
            state_ != WifiP2pState::kConnected) {
          return;
        }
        if (!ev.sta_interface_address.empty()) {
          connected_sta_macs_.insert(ev.sta_interface_address);
          if (target_peer_dev_addr_.empty() &&
              !ev.sta_p2p_device_address.empty()) {
            target_peer_dev_addr_ = ev.sta_p2p_device_address;
          }
          if (target_peer_iface_addr_.empty() &&
              (target_peer_dev_addr_.empty() ||
               ev.sta_p2p_device_address == target_peer_dev_addr_)) {
            target_peer_iface_addr_ = ev.sta_interface_address;
          }
        }
        if (!ev.sta_ip_address.empty()) {
          hinted_sta_ip_ = ev.sta_ip_address;
        }
        if (state_ == WifiP2pState::kGroupFormed) {
          gen = connection_generation_;
          poll_now = true;
        }
      }
      if (poll_now) {
        ScheduleNextIpPollOnLoop(gen);
      }
      break;
    }

    case WpaEventType::kApStaDisconnected: {
      bool should_disconnect = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!ev.sta_interface_address.empty()) {
          connected_sta_macs_.erase(ev.sta_interface_address);
        }
        if ((state_ == WifiP2pState::kConnected ||
             state_ == WifiP2pState::kGroupFormed) &&
            current_group_ &&
            current_group_->role == WifiP2pGroupRole::kOwner &&
            connected_sta_macs_.empty() &&
            (!ev.sta_p2p_device_address.empty()
                 ? (ev.sta_p2p_device_address == target_peer_dev_addr_)
                 : (ev.sta_interface_address == target_peer_iface_addr_))) {
          should_disconnect = true;
        }
      }
      if (should_disconnect) {
        Disconnect();
      }
      break;
    }

    case WpaEventType::kGroupRemoved: {
      DetachGroupMonitorOnLoop();
      bool should_notify = false;
      {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (state_ == WifiP2pState::kUninitialized) {
          return;
        }
        if (state_ == WifiP2pState::kGroupFormed ||
            state_ == WifiP2pState::kConnected ||
            state_ == WifiP2pState::kDisconnecting ||
            state_ == WifiP2pState::kConnecting) {
          ++connection_generation_;
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
          should_notify = true;
        }
      }

      auto token = alive_token_;
      cmd_runner_->PostTask([this, token]() {
        if (!token || !token->alive.load()) {
          return;
        }
        ip_configurator_->Cleanup();
      });

      if (should_notify) {
        NotifyObserver([](WifiP2pObserver* obs) { obs->OnDisconnected(); });
      }
      break;
    }

    case WpaEventType::kTerminating: {
      HandleChannelBrokenOnLoop();
      break;
    }

    case WpaEventType::kGroupFormationSuccess:
    case WpaEventType::kUnknown:
      break;
  }
}

void LinuxWifiP2pManager::StartConnectTimerOnLoop(uint64_t gen) {
  auto token = alive_token_;
  int timeout_ms =
      config_.connect_timeout_ms > 0 ? config_.connect_timeout_ms : 30000;
  event_thread_->PostDelayedTask(
      [this, token, gen]() {
        if (!token || !token->alive.load()) {
          return;
        }
        WpaCtrlChannel* ch = nullptr;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          if (connection_generation_ != gen ||
              state_ != WifiP2pState::kConnecting) {
            return;
          }
          ++connection_generation_;
          ResetConnectionContextLocked();
          state_ = WifiP2pState::kIdle;
          ch = main_channel_.get();
        }
        if (ch && cmd_runner_) {
          cmd_runner_->PostTask([token, ch]() {
            if (token && token->alive.load()) {
              std::string reply;
              ch->Request("P2P_CANCEL", &reply);
            }
          });
        }
        NotifyObserver([](WifiP2pObserver* obs) { obs->OnError(TIMED_OUT); });
      },
      timeout_ms);
}

void LinuxWifiP2pManager::StartIpConfigPollingOnLoop(uint64_t gen) {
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
              state_ == WifiP2pState::kGroupFormed) {
            timed_out = true;
          }
        }
        if (timed_out) {
          AVE_LOG(LS_WARNING) << "IP configuration timed out for P2P group";
          NotifyObserver([](WifiP2pObserver* obs) { obs->OnError(TIMED_OUT); });
          Disconnect();
        }
      },
      timeout_ms);

  ScheduleNextIpPollOnLoop(gen);
}

void LinuxWifiP2pManager::ScheduleNextIpPollOnLoop(uint64_t gen) {
  auto token = alive_token_;
  WifiP2pGroup group;
  std::set<std::string> candidate_macs;
  bool allow_single_fallback = false;
  std::string hinted_ip;
  uint64_t epoch = 0;

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (connection_generation_ != gen || state_ != WifiP2pState::kGroupFormed ||
        !current_group_) {
      return;
    }
    epoch = lifecycle_epoch_;
    group = *current_group_;
    hinted_ip = hinted_sta_ip_;
    if (!target_peer_iface_addr_.empty()) {
      candidate_macs.insert(target_peer_iface_addr_);
    }
    if (!target_peer_dev_addr_.empty()) {
      candidate_macs.insert(target_peer_dev_addr_);
    }
    if (!group.group_owner_address.empty() &&
        group.role == WifiP2pGroupRole::kClient) {
      candidate_macs.insert(group.group_owner_address);
    }
    for (const auto& sta_mac : connected_sta_macs_) {
      candidate_macs.insert(sta_mac);
    }
    allow_single_fallback = (group.role == WifiP2pGroupRole::kOwner)
                                ? (connected_sta_macs_.size() == 1 ||
                                   !target_peer_dev_addr_.empty())
                                : true;
  }

  cmd_runner_->PostTask([this, token, epoch, gen, group, candidate_macs,
                         allow_single_fallback, hinted_ip]() {
    if (!token || !token->alive.load()) {
      return;
    }
    std::string local_ip;
    std::string peer_ip;
    status_t st = E_AGAIN;
    if (group.role == WifiP2pGroupRole::kOwner) {
      st = ip_configurator_->PollGroupOwnerAddresses(
          candidate_macs, allow_single_fallback, &local_ip, &peer_ip);
      if (st == E_AGAIN && !hinted_ip.empty() && hinted_ip != config_.go_ip) {
        local_ip = config_.go_ip;
        peer_ip = hinted_ip;
        st = OK;
      }
    } else {
      st = ip_configurator_->PollGroupClientAddresses(candidate_macs, &local_ip,
                                                      &peer_ip);
    }

    event_thread_->PostTask([this, token, epoch, gen, st, local_ip, peer_ip]() {
      if (!token || !token->alive.load()) {
        return;
      }
      if (st == OK) {
        WifiP2pConnection conn;
        bool emit_ready = false;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          if (lifecycle_epoch_ != epoch || connection_generation_ != gen ||
              state_ != WifiP2pState::kGroupFormed || !current_group_) {
            return;
          }
          conn.group = *current_group_;
          conn.peer_device_address = target_peer_dev_addr_;
          conn.peer_interface_address = target_peer_iface_addr_;
          conn.local_ip = local_ip;
          conn.peer_ip = peer_ip;
          current_connection_ = conn;
          state_ = WifiP2pState::kConnected;
          emit_ready = true;
        }
        if (emit_ready) {
          NotifyObserver(
              [conn](WifiP2pObserver* obs) { obs->OnConnectionReady(conn); });
        }
      } else if (st == E_AGAIN) {
        event_thread_->PostDelayedTask(
            [this, token, gen]() {
              if (token && token->alive.load()) {
                ScheduleNextIpPollOnLoop(gen);
              }
            },
            kIpPollIntervalMs);
      } else {
        bool active_group = false;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          active_group =
              (lifecycle_epoch_ == epoch && connection_generation_ == gen &&
               state_ == WifiP2pState::kGroupFormed);
        }
        if (active_group) {
          NotifyObserver([st](WifiP2pObserver* obs) { obs->OnError(st); });
          Disconnect();
        }
      }
    });
  });
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
