// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#include "base/net/mdns/mdns_manager.h"

#include <poll.h>
#include <sys/socket.h>

#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <map>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

#include "base/net/dispatcher.h"
#include "base/net/mdns/mdns_manager_platform.h"
#include "base/net/socket_server.h"
#include "base/net/socket_thread.h"
#include "base/task_util/default_task_runner_factory.h"
#include "base/task_util/task_runner.h"

extern "C" {
#include "mdns.h"
}

namespace ave {
namespace base {
namespace net {
namespace mdns {
namespace {

constexpr std::string_view kLocalDomain = "local.";
constexpr std::string_view kDnsSdServicesType = "_services._dns-sd._udp.";
constexpr std::string_view kDnsSdServicesQueryName =
    "_services._dns-sd._udp.local.";
constexpr size_t kPacketWords = 512;

bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

class DiscoveryState;
class RegistrationState;
class ResolutionState;

struct ManagerState {
  TaskRunner* const callback_runner;
  SocketThread* const io_thread;
  std::mutex mutex;
  uint64_t next_operation_id = 1;
  std::map<uint64_t, std::shared_ptr<DiscoveryState>> discoveries;
  std::map<uint64_t, std::shared_ptr<RegistrationState>> registrations;
  std::map<uint64_t, std::shared_ptr<ResolutionState>> resolutions;
  bool initialized = false;

  ManagerState(TaskRunner* callback_runner, SocketThread* io_thread)
      : callback_runner(callback_runner), io_thread(io_thread) {}
};

void PostDiscoveryStarted(const std::shared_ptr<ManagerState>& manager,
                          const MdnsDiscoveryCallbacks& callbacks,
                          const std::string& service_type) {
  if (callbacks.on_started) {
    manager->callback_runner->PostTask(
        [callback = callbacks.on_started, service_type] {
          callback(service_type);
        });
  }
}

class DiscoveryState final
    : public Dispatcher,
      public std::enable_shared_from_this<DiscoveryState> {
 public:
  DiscoveryState(std::shared_ptr<ManagerState> manager,
                 std::string service_type,
                 MdnsDiscoveryCallbacks callbacks)
      : manager_(std::move(manager)),
        service_type_(std::move(service_type)),
        query_name_(service_type_ + std::string(kLocalDomain)),
        is_dns_sd_services_query_(service_type_ == kDnsSdServicesType),
        callbacks_(std::move(callbacks)) {}

  ~DiscoveryState() override {
    if (socket_ >= 0) {
      mdns_socket_close(socket_);
    }
  }

  bool Start() {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = 0;
    socket_ = mdns_socket_open_ipv4(&address);
    if (socket_ < 0) {
      return false;
    }
    manager_->io_thread->socket_server()->Add(this);
    query_id_ =
        mdns_query_send(socket_, MDNS_RECORDTYPE_PTR, query_name_.data(),
                        query_name_.size(), buffer_.data(), sizeof(buffer_), 0);
    if (query_id_ < 0) {
      manager_->io_thread->socket_server()->Remove(this);
      mdns_socket_close(socket_);
      socket_ = -1;
      return false;
    }
    PostDiscoveryStarted(manager_, callbacks_, service_type_);
    return true;
  }

  void Stop() {
    if (socket_ >= 0) {
      manager_->io_thread->socket_server()->Remove(this);
      mdns_socket_close(socket_);
      socket_ = -1;
    }
    if (callbacks_.on_stopped) {
      manager_->callback_runner->PostTask(
          [callback = callbacks_.on_stopped, type = service_type_] {
            callback(type);
          });
    }
  }

  int32_t GetDescriptor() override { return socket_; }
  bool IsDescriptorClosed() override { return socket_ < 0; }
  uint32_t GetRequestedEvents() override { return DE_READ; }

  void OnEvent(uint32_t events, int32_t error) override {
    if (error != 0 || !(events & DE_READ) || socket_ < 0) {
      return;
    }
    while (mdns_query_recv(socket_, buffer_.data(), sizeof(buffer_),
                           &DiscoveryState::RecordCallback, this,
                           query_id_) > 0) {
    }
  }

 private:
  static int RecordCallback(int /*socket*/,
                            const sockaddr* /*from*/,
                            size_t /*address_length*/,
                            mdns_entry_type_t entry,
                            uint16_t /*query_id*/,
                            uint16_t record_type,
                            uint16_t /*record_class*/,
                            uint32_t /*ttl*/,
                            const void* data,
                            size_t size,
                            size_t name_offset,
                            size_t /*name_length*/,
                            size_t record_offset,
                            size_t record_length,
                            void* user_data) {
    auto* discovery = static_cast<DiscoveryState*>(user_data);
    if (entry != MDNS_ENTRYTYPE_ANSWER || record_type != MDNS_RECORDTYPE_PTR) {
      return 0;
    }

    std::array<char, 256> name_buffer{};
    size_t offset = name_offset;
    mdns_string_t name = mdns_string_extract(
        data, size, &offset, name_buffer.data(), name_buffer.size());
    if (std::string_view(name.str, name.length) != discovery->query_name_) {
      return 0;
    }

    std::array<char, 256> instance_buffer{};
    mdns_string_t instance =
        mdns_record_parse_ptr(data, size, record_offset, record_length,
                              instance_buffer.data(), instance_buffer.size());
    const std::string instance_name(instance.str, instance.length);
    if (discovery->is_dns_sd_services_query_) {
      if (!instance_name.ends_with(kLocalDomain)) {
        return 0;
      }
      MdnsServiceInfo service_info;
      service_info.service_type = instance_name.substr(
          0, instance_name.size() - std::string_view(kLocalDomain).size());
      service_info.domain = kLocalDomain;
      discovery->PostFound(std::move(service_info));
      return 0;
    }
    if (!instance_name.ends_with(discovery->query_name_)) {
      return 0;
    }

    MdnsServiceInfo service_info;
    service_info.service_type = discovery->service_type_;
    service_info.domain = kLocalDomain;
    service_info.service_name = instance_name.substr(
        0, instance_name.size() - discovery->query_name_.size());
    if (!service_info.service_name.empty() &&
        service_info.service_name.back() == '.') {
      service_info.service_name.pop_back();
    }
    if (service_info.service_name.empty()) {
      return 0;
    }
    discovery->PostFound(std::move(service_info));
    return 0;
  }

  void PostFound(MdnsServiceInfo service_info) {
    if (!callbacks_.on_service_found) {
      return;
    }
    manager_->callback_runner->PostTask(
        [callback = callbacks_.on_service_found,
         service_info = std::move(service_info)] { callback(service_info); });
  }

  const std::shared_ptr<ManagerState> manager_;
  const std::string service_type_;
  const std::string query_name_;
  const bool is_dns_sd_services_query_;
  const MdnsDiscoveryCallbacks callbacks_;
  std::array<uint32_t, kPacketWords> buffer_{};
  int socket_ = -1;
  int query_id_ = 0;
};

class RegistrationState final
    : public Dispatcher,
      public std::enable_shared_from_this<RegistrationState> {
 public:
  RegistrationState(std::shared_ptr<ManagerState> manager,
                    MdnsServiceInfo service_info,
                    MdnsRegistrationCallbacks callbacks)
      : manager_(std::move(manager)),
        service_info_(std::move(service_info)),
        callbacks_(std::move(callbacks)) {
    service_type_name_ = service_info_.service_type + service_info_.domain;
    instance_name_ = service_info_.service_name + "." + service_type_name_;
    std::string host = service_info_.host_name;
    if (host.empty()) {
      host = service_info_.service_name;
    }
    if (!host.ends_with(".")) {
      host += ".";
    }
    if (!host.ends_with("local.")) {
      host += "local.";
    }
    host_name_ = std::move(host);
    BuildRecords();
  }

  ~RegistrationState() override {
    if (socket_ >= 0) {
      mdns_socket_close(socket_);
    }
  }

  bool Start() {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr =
        has_ipv4_ ? a_record_.data.a.addr.sin_addr.s_addr : INADDR_ANY;
    address.sin_port = htons(MDNS_PORT);
    socket_ = mdns_socket_open_ipv4(&address);
    if (socket_ < 0 && has_ipv4_) {
      address.sin_addr.s_addr = INADDR_ANY;
      socket_ = mdns_socket_open_ipv4(&address);
    }
    if (socket_ < 0) {
      return false;
    }
    // RFC 6762 Section 11: mDNS multicast packets must use IP TTL 255.
    const unsigned char ttl = 255;
    ::setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    manager_->io_thread->socket_server()->Add(this);
    Announce(false);
    if (callbacks_.on_registered) {
      manager_->callback_runner->PostTask(
          [callback = callbacks_.on_registered, service = service_info_] {
            callback(service);
          });
    }
    return true;
  }

  void Stop() {
    if (socket_ < 0) {
      return;
    }
    Announce(true);
    manager_->io_thread->socket_server()->Remove(this);
    mdns_socket_close(socket_);
    socket_ = -1;
    if (callbacks_.on_unregistered) {
      manager_->callback_runner->PostTask(
          [callback = callbacks_.on_unregistered, service = service_info_] {
            callback(service);
          });
    }
  }

  int32_t GetDescriptor() override { return socket_; }
  bool IsDescriptorClosed() override { return socket_ < 0; }
  uint32_t GetRequestedEvents() override { return DE_READ; }

  void OnEvent(uint32_t events, int32_t error) override {
    if (error != 0 || !(events & DE_READ) || socket_ < 0) {
      return;
    }
    // Drain all queued datagrams because PhysicalSocketServer uses EPOLLET.
    while (socket_ >= 0) {
      struct pollfd pfd{};
      pfd.fd = socket_;
      pfd.events = POLLIN;
      if (::poll(&pfd, 1, 0) <= 0 || (pfd.revents & POLLIN) == 0) {
        break;
      }
      mdns_socket_listen(socket_, buffer_.data(), sizeof(buffer_),
                         &RegistrationState::RecordCallback, this);
    }
  }

 private:
  static mdns_string_t MakeString(std::string_view value) {
    return {.str = value.data(), .length = value.size()};
  }

  void BuildRecords() {
    dns_sd_ptr_record_ = {
        .name = MakeString(kDnsSdServicesQueryName),
        .type = MDNS_RECORDTYPE_PTR,
        .data = {.ptr = {.name = MakeString(service_type_name_)}},
        .rclass = 0,
        .ttl = 0};
    ptr_record_ = {.name = MakeString(service_type_name_),
                   .type = MDNS_RECORDTYPE_PTR,
                   .data = {.ptr = {.name = MakeString(instance_name_)}},
                   .rclass = 0,
                   .ttl = 0};
    srv_record_ = {.name = MakeString(instance_name_),
                   .type = MDNS_RECORDTYPE_SRV,
                   .data = {.srv = {.priority = 0,
                                    .weight = 0,
                                    .port = service_info_.port,
                                    .name = MakeString(host_name_)}},
                   .rclass = 0,
                   .ttl = 0};
    for (const IPAddress& address : service_info_.addresses) {
      if (address.family() == AF_INET && !has_ipv4_) {
        sockaddr_in address4{};
        address4.sin_family = AF_INET;
        address4.sin_addr = address.ipv4();
        a_record_ = {.name = MakeString(host_name_),
                     .type = MDNS_RECORDTYPE_A,
                     .data = {.a = {.addr = address4}},
                     .rclass = 0,
                     .ttl = 0};
        has_ipv4_ = true;
      } else if (address.family() == AF_INET6 && !has_ipv6_) {
        sockaddr_in6 address6{};
        address6.sin6_family = AF_INET6;
        address6.sin6_addr = address.ipv6();
        aaaa_record_ = {.name = MakeString(host_name_),
                        .type = MDNS_RECORDTYPE_AAAA,
                        .data = {.aaaa = {.addr = address6}},
                        .rclass = 0,
                        .ttl = 0};
        has_ipv6_ = true;
      }
    }
    for (const auto& [key, value] : service_info_.txt_records) {
      txt_keys_.push_back(key);
      txt_values_.emplace_back(value.begin(), value.end());
    }
    for (size_t index = 0; index < txt_keys_.size(); ++index) {
      txt_records_.push_back(
          {.name = MakeString(instance_name_),
           .type = MDNS_RECORDTYPE_TXT,
           .data = {.txt = {.key = MakeString(txt_keys_[index]),
                            .value = MakeString(txt_values_[index])}},
           .rclass = 0,
           .ttl = 0});
    }
  }

  std::vector<mdns_record_t> AdditionalRecords(bool include_srv = true) const {
    std::vector<mdns_record_t> records;
    if (include_srv) {
      records.push_back(srv_record_);
    }
    if (has_ipv4_) {
      records.push_back(a_record_);
    }
    if (has_ipv6_) {
      records.push_back(aaaa_record_);
    }
    records.insert(records.end(), txt_records_.begin(), txt_records_.end());
    return records;
  }

  void Announce(bool goodbye) {
    const std::vector<mdns_record_t> additional = AdditionalRecords();
    if (goodbye) {
      // Send goodbye (TTL=0) twice to reduce the chance of Wi-Fi UDP multicast
      // loss leaving stale entries in peer caches (RFC 6762 Section 10.1).
      for (int i = 0; i < 2; ++i) {
        mdns_goodbye_multicast(socket_, buffer_.data(), sizeof(buffer_),
                               ptr_record_, nullptr, 0, additional.data(),
                               additional.size());
      }
    } else {
      mdns_announce_multicast(socket_, buffer_.data(), sizeof(buffer_),
                              ptr_record_, nullptr, 0, additional.data(),
                              additional.size());
    }
  }

  static int RecordCallback(int socket,
                            const sockaddr* from,
                            size_t from_length,
                            mdns_entry_type_t entry,
                            uint16_t query_id,
                            uint16_t record_type,
                            uint16_t record_class,
                            uint32_t /*ttl*/,
                            const void* data,
                            size_t size,
                            size_t name_offset,
                            size_t /*name_length*/,
                            size_t /*record_offset*/,
                            size_t /*record_length*/,
                            void* user_data) {
    if (entry != MDNS_ENTRYTYPE_QUESTION) {
      return 0;
    }
    auto* registration = static_cast<RegistrationState*>(user_data);
    std::array<char, 256> name_buffer{};
    size_t offset = name_offset;
    const mdns_string_t name = mdns_string_extract(
        data, size, &offset, name_buffer.data(), name_buffer.size());
    const std::string_view query_name(name.str, name.length);
    const bool unicast = (record_class & MDNS_UNICAST_RESPONSE) != 0;
    const auto answer = [&](mdns_record_t primary,
                            const std::vector<mdns_record_t>& additional) {
      if (unicast) {
        mdns_query_answer_unicast(
            socket, from, from_length, registration->buffer_.data(),
            sizeof(registration->buffer_), query_id,
            static_cast<mdns_record_type_t>(record_type), name.str, name.length,
            primary, nullptr, 0, additional.data(), additional.size());
      } else {
        mdns_query_answer_multicast(
            socket, registration->buffer_.data(), sizeof(registration->buffer_),
            primary, nullptr, 0, additional.data(), additional.size());
      }
    };
    if ((record_type == MDNS_RECORDTYPE_PTR ||
         record_type == MDNS_RECORDTYPE_ANY) &&
        EqualsIgnoreCase(query_name, kDnsSdServicesQueryName)) {
      answer(registration->dns_sd_ptr_record_, {});
    } else if ((record_type == MDNS_RECORDTYPE_PTR ||
                record_type == MDNS_RECORDTYPE_ANY) &&
               EqualsIgnoreCase(query_name, registration->service_type_name_)) {
      answer(registration->ptr_record_, registration->AdditionalRecords(true));
    } else if ((record_type == MDNS_RECORDTYPE_SRV ||
                record_type == MDNS_RECORDTYPE_TXT ||
                record_type == MDNS_RECORDTYPE_ANY) &&
               EqualsIgnoreCase(query_name, registration->instance_name_)) {
      answer(registration->srv_record_, registration->AdditionalRecords(false));
    } else if ((record_type == MDNS_RECORDTYPE_A ||
                record_type == MDNS_RECORDTYPE_ANY) &&
               registration->has_ipv4_ &&
               EqualsIgnoreCase(query_name, registration->host_name_)) {
      answer(registration->a_record_, {});
    } else if ((record_type == MDNS_RECORDTYPE_AAAA ||
                record_type == MDNS_RECORDTYPE_ANY) &&
               registration->has_ipv6_ &&
               EqualsIgnoreCase(query_name, registration->host_name_)) {
      answer(registration->aaaa_record_, {});
    }
    return 0;
  }

  const std::shared_ptr<ManagerState> manager_;
  const MdnsServiceInfo service_info_;
  const MdnsRegistrationCallbacks callbacks_;
  std::string service_type_name_;
  std::string instance_name_;
  std::string host_name_;
  std::vector<std::string> txt_keys_;
  std::vector<std::string> txt_values_;
  std::vector<mdns_record_t> txt_records_;
  mdns_record_t ptr_record_{};
  mdns_record_t dns_sd_ptr_record_{};
  mdns_record_t srv_record_{};
  mdns_record_t a_record_{};
  mdns_record_t aaaa_record_{};
  std::array<uint32_t, kPacketWords> buffer_{};
  int socket_ = -1;
  bool has_ipv4_ = false;
  bool has_ipv6_ = false;
};

class ResolutionState final
    : public Dispatcher,
      public std::enable_shared_from_this<ResolutionState> {
 public:
  ResolutionState(std::shared_ptr<ManagerState> manager,
                  MdnsServiceInfo service_info,
                  MdnsResolveCallbacks callbacks)
      : manager_(std::move(manager)),
        result_(std::move(service_info)),
        callbacks_(std::move(callbacks)),
        instance_name_(result_.service_name + "." + result_.service_type +
                       result_.domain) {}

  ~ResolutionState() override {
    if (socket_ >= 0) {
      mdns_socket_close(socket_);
    }
  }

  bool Start() {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    socket_ = mdns_socket_open_ipv4(&address);
    if (socket_ < 0) {
      return false;
    }
    manager_->io_thread->socket_server()->Add(this);
    query_id_ = mdns_query_send(socket_, MDNS_RECORDTYPE_SRV,
                                instance_name_.data(), instance_name_.size(),
                                buffer_.data(), sizeof(buffer_), 0);
    if (query_id_ < 0) {
      manager_->io_thread->socket_server()->Remove(this);
      mdns_socket_close(socket_);
      socket_ = -1;
      return false;
    }
    auto self = shared_from_this();
    manager_->io_thread->PostDelayedTask(
        [self] { self->Finish(MdnsError::kTimeout); }, 2000);
    return true;
  }

  void Stop() { Close(); }

  int32_t GetDescriptor() override { return socket_; }
  bool IsDescriptorClosed() override { return socket_ < 0; }
  uint32_t GetRequestedEvents() override { return DE_READ; }

  void OnEvent(uint32_t events, int32_t error) override {
    if (error != 0 || !(events & DE_READ) || socket_ < 0) {
      return;
    }
    while (mdns_query_recv(socket_, buffer_.data(), sizeof(buffer_),
                           &ResolutionState::RecordCallback, this,
                           query_id_) > 0) {
    }
  }

 private:
  void Close() {
    if (socket_ >= 0) {
      manager_->io_thread->socket_server()->Remove(this);
      mdns_socket_close(socket_);
      socket_ = -1;
    }
  }

  void Finish(MdnsError error) {
    if (finished_.exchange(true)) {
      return;
    }
    Close();
    if (error == MdnsError::kOk && callbacks_.on_resolved) {
      manager_->callback_runner->PostTask(
          [callback = callbacks_.on_resolved, service = result_] {
            callback(service);
          });
    } else if (error != MdnsError::kOk && callbacks_.on_failed) {
      manager_->callback_runner->PostTask(
          [callback = callbacks_.on_failed, service = result_, error] {
            callback(service, error);
          });
    }
  }

  static int RecordCallback(int /*socket*/,
                            const sockaddr* /*from*/,
                            size_t /*from_length*/,
                            mdns_entry_type_t entry,
                            uint16_t /*query_id*/,
                            uint16_t record_type,
                            uint16_t /*record_class*/,
                            uint32_t /*ttl*/,
                            const void* data,
                            size_t size,
                            size_t name_offset,
                            size_t /*name_length*/,
                            size_t record_offset,
                            size_t record_length,
                            void* user_data) {
    if (entry == MDNS_ENTRYTYPE_QUESTION) {
      return 0;
    }
    auto* resolution = static_cast<ResolutionState*>(user_data);
    std::array<char, 256> name_buffer{};
    size_t offset = name_offset;
    const mdns_string_t name = mdns_string_extract(
        data, size, &offset, name_buffer.data(), name_buffer.size());
    const std::string_view record_name(name.str, name.length);
    if (record_type == MDNS_RECORDTYPE_SRV &&
        record_name == resolution->instance_name_) {
      std::array<char, 256> host_buffer{};
      const mdns_record_srv_t srv =
          mdns_record_parse_srv(data, size, record_offset, record_length,
                                host_buffer.data(), host_buffer.size());
      resolution->result_.host_name.assign(srv.name.str, srv.name.length);
      resolution->result_.port = srv.port;
      resolution->has_srv_ = true;
    } else if (record_type == MDNS_RECORDTYPE_A &&
               record_name == resolution->result_.host_name) {
      sockaddr_in address{};
      if (mdns_record_parse_a(data, size, record_offset, record_length,
                              &address)) {
        resolution->result_.addresses.emplace_back(address.sin_addr);
      }
    } else if (record_type == MDNS_RECORDTYPE_AAAA &&
               record_name == resolution->result_.host_name) {
      sockaddr_in6 address{};
      if (mdns_record_parse_aaaa(data, size, record_offset, record_length,
                                 &address)) {
        resolution->result_.addresses.emplace_back(address.sin6_addr);
      }
    } else if (record_type == MDNS_RECORDTYPE_TXT &&
               record_name == resolution->instance_name_) {
      std::array<mdns_record_txt_t, 32> records{};
      const size_t count =
          mdns_record_parse_txt(data, size, record_offset, record_length,
                                records.data(), records.size());
      for (size_t index = 0; index < count; ++index) {
        resolution->result_.txt_records[std::string(
            records[index].key.str, records[index].key.length)] =
            std::vector<uint8_t>(
                records[index].value.str,
                records[index].value.str + records[index].value.length);
      }
    }
    if (resolution->has_srv_ && !resolution->finish_scheduled_.exchange(true)) {
      auto self = resolution->shared_from_this();
      resolution->manager_->io_thread->PostDelayedTask(
          [self] { self->Finish(MdnsError::kOk); }, 20);
    }
    return 0;
  }

  const std::shared_ptr<ManagerState> manager_;
  MdnsServiceInfo result_;
  const MdnsResolveCallbacks callbacks_;
  const std::string instance_name_;
  std::array<uint32_t, kPacketWords> buffer_{};
  int socket_ = -1;
  int query_id_ = 0;
  bool has_srv_ = false;
  std::atomic<bool> finish_scheduled_ = false;
  std::atomic<bool> finished_ = false;
};

void StopDiscovery(const std::shared_ptr<ManagerState>& manager,
                   uint64_t operation_id) {
  manager->io_thread->PostTask([manager, operation_id] {
    std::shared_ptr<DiscoveryState> discovery;
    {
      std::scoped_lock lock(manager->mutex);
      const auto it = manager->discoveries.find(operation_id);
      if (it == manager->discoveries.end()) {
        return;
      }
      discovery = std::move(it->second);
      manager->discoveries.erase(it);
    }
    discovery->Stop();
  });
}

class DiscoveryOperation final : public MdnsOperation {
 public:
  DiscoveryOperation(std::shared_ptr<ManagerState> manager,
                     uint64_t operation_id)
      : manager_(std::move(manager)), operation_id_(operation_id) {}
  ~DiscoveryOperation() override { Stop(); }

  void Stop() override {
    if (active_.exchange(false)) {
      StopDiscovery(manager_, operation_id_);
    }
  }
  bool is_active() const override { return active_; }

 private:
  const std::shared_ptr<ManagerState> manager_;
  const uint64_t operation_id_;
  std::atomic<bool> active_ = true;
};

void StopRegistration(const std::shared_ptr<ManagerState>& manager,
                      uint64_t operation_id) {
  manager->io_thread->PostTask([manager, operation_id] {
    std::shared_ptr<RegistrationState> registration;
    {
      std::scoped_lock lock(manager->mutex);
      const auto it = manager->registrations.find(operation_id);
      if (it == manager->registrations.end()) {
        return;
      }
      registration = std::move(it->second);
      manager->registrations.erase(it);
    }
    registration->Stop();
  });
}

class RegistrationOperation final : public MdnsOperation {
 public:
  RegistrationOperation(std::shared_ptr<ManagerState> manager,
                        uint64_t operation_id)
      : manager_(std::move(manager)), operation_id_(operation_id) {}
  ~RegistrationOperation() override { Stop(); }

  void Stop() override {
    if (active_.exchange(false)) {
      StopRegistration(manager_, operation_id_);
    }
  }
  bool is_active() const override { return active_; }

 private:
  const std::shared_ptr<ManagerState> manager_;
  const uint64_t operation_id_;
  std::atomic<bool> active_ = true;
};

void StopResolution(const std::shared_ptr<ManagerState>& manager,
                    uint64_t operation_id) {
  manager->io_thread->PostTask([manager, operation_id] {
    std::shared_ptr<ResolutionState> resolution;
    {
      std::scoped_lock lock(manager->mutex);
      const auto it = manager->resolutions.find(operation_id);
      if (it == manager->resolutions.end()) {
        return;
      }
      resolution = std::move(it->second);
      manager->resolutions.erase(it);
    }
    resolution->Stop();
  });
}

class ResolutionOperation final : public MdnsOperation {
 public:
  ResolutionOperation(std::shared_ptr<ManagerState> manager,
                      uint64_t operation_id)
      : manager_(std::move(manager)), operation_id_(operation_id) {}
  ~ResolutionOperation() override { Stop(); }

  void Stop() override {
    if (active_.exchange(false)) {
      StopResolution(manager_, operation_id_);
    }
  }
  bool is_active() const override { return active_; }

 private:
  const std::shared_ptr<ManagerState> manager_;
  const uint64_t operation_id_;
  std::atomic<bool> active_ = true;
};

class SocketThreadMdnsManager final : public MdnsManager {
 public:
  explicit SocketThreadMdnsManager(MdnsManagerConfig config)
      : owned_task_runner_factory_(config.task_runner_factory
                                       ? nullptr
                                       : CreateDefaultTaskRunnerFactory()) {
    TaskRunnerFactory* task_runner_factory = config.task_runner_factory;
    if (!task_runner_factory) {
      task_runner_factory = owned_task_runner_factory_.get();
    }
    callback_runner_ =
        std::make_unique<TaskRunner>(task_runner_factory->CreateTaskRunner(
            "mdns_callback", TaskRunnerFactory::Priority::NORMAL));
    if (config.io_thread) {
      io_thread_ = config.io_thread;
    } else {
      owned_io_thread_ = std::make_unique<SocketThread>();
      io_thread_ = owned_io_thread_.get();
    }
    state_ = std::make_shared<ManagerState>(callback_runner_.get(), io_thread_);
  }
  ~SocketThreadMdnsManager() override { Deinitialize(); }

  MdnsError Initialize() override {
    std::scoped_lock lock(state_->mutex);
    if (state_->initialized) {
      return MdnsError::kAlreadyActive;
    }
    if (owned_io_thread_) {
      owned_io_thread_->Start();
    }
    state_->initialized = true;
    return MdnsError::kOk;
  }

  void Deinitialize() override {
    {
      std::scoped_lock lock(state_->mutex);
      if (!state_->initialized) {
        return;
      }
      state_->initialized = false;
    }
    state_->io_thread->Invoke([state = state_] {
      std::vector<std::shared_ptr<DiscoveryState>> discoveries;
      std::vector<std::shared_ptr<RegistrationState>> registrations;
      std::vector<std::shared_ptr<ResolutionState>> resolutions;
      {
        std::scoped_lock lock(state->mutex);
        for (auto& [operation_id, discovery] : state->discoveries) {
          discoveries.push_back(std::move(discovery));
        }
        state->discoveries.clear();
        for (auto& [operation_id, registration] : state->registrations) {
          registrations.push_back(std::move(registration));
        }
        state->registrations.clear();
        for (auto& [operation_id, resolution] : state->resolutions) {
          resolutions.push_back(std::move(resolution));
        }
        state->resolutions.clear();
      }
      for (const auto& discovery : discoveries) {
        discovery->Stop();
      }
      for (const auto& registration : registrations) {
        registration->Stop();
      }
      for (const auto& resolution : resolutions) {
        resolution->Stop();
      }
    });
    if (owned_io_thread_) {
      owned_io_thread_->Stop();
    }
  }

  MdnsError RegisterService(
      MdnsServiceInfo service_info,
      MdnsRegistrationCallbacks callbacks,
      std::unique_ptr<MdnsRegistration>* registration) override {
    if (!IsInitialized()) {
      return MdnsError::kNotInitialized;
    }
    if (!registration ||
        NormalizeMdnsServiceInfo(&service_info, true) != MdnsError::kOk) {
      return MdnsError::kInvalidArgument;
    }
    if (service_info.network_scope.kind !=
        MdnsNetworkScopeKind::kAllInterfaces) {
      return MdnsError::kUnsupported;
    }
    uint64_t operation_id = 0;
    {
      std::scoped_lock lock(state_->mutex);
      operation_id = state_->next_operation_id++;
    }
    auto state = std::make_shared<RegistrationState>(
        state_, std::move(service_info), std::move(callbacks));
    bool started = false;
    state_->io_thread->Invoke([&] {
      started = state->Start();
      if (started) {
        std::scoped_lock lock(state_->mutex);
        state_->registrations.emplace(operation_id, state);
      }
    });
    if (!started) {
      return MdnsError::kNetworkUnavailable;
    }
    *registration =
        std::make_unique<RegistrationOperation>(state_, operation_id);
    return MdnsError::kOk;
  }

  MdnsError StartDiscovery(std::string service_type,
                           MdnsNetworkScope network_scope,
                           MdnsDiscoveryCallbacks callbacks,
                           std::unique_ptr<MdnsDiscovery>* discovery) override {
    if (!IsInitialized()) {
      return MdnsError::kNotInitialized;
    }
#if defined(__ANDROID__)
    return MdnsError::kUnsupported;
#else
    MdnsServiceInfo request;
    request.service_type = std::move(service_type);
    request.network_scope = network_scope;
    if (!discovery ||
        NormalizeMdnsServiceInfo(&request, false) != MdnsError::kOk) {
      return MdnsError::kInvalidArgument;
    }
    if (network_scope.kind != MdnsNetworkScopeKind::kAllInterfaces) {
      return MdnsError::kUnsupported;
    }
    uint64_t operation_id = 0;
    {
      std::scoped_lock lock(state_->mutex);
      operation_id = state_->next_operation_id++;
    }
    auto state = std::make_shared<DiscoveryState>(state_, request.service_type,
                                                  std::move(callbacks));
    bool started = false;
    state_->io_thread->Invoke([&] {
      started = state->Start();
      if (started) {
        std::scoped_lock lock(state_->mutex);
        state_->discoveries.emplace(operation_id, state);
      }
    });
    if (!started) {
      return MdnsError::kNetworkUnavailable;
    }
    *discovery = std::make_unique<DiscoveryOperation>(state_, operation_id);
    return MdnsError::kOk;
#endif
  }

  MdnsError ResolveService(
      MdnsServiceInfo service_info,
      MdnsResolveCallbacks callbacks,
      std::unique_ptr<MdnsResolution>* resolution) override {
    if (!IsInitialized()) {
      return MdnsError::kNotInitialized;
    }
    if (!resolution ||
        NormalizeMdnsServiceInfo(&service_info, false) != MdnsError::kOk ||
        service_info.service_name.empty()) {
      return MdnsError::kInvalidArgument;
    }
    if (service_info.network_scope.kind !=
        MdnsNetworkScopeKind::kAllInterfaces) {
      return MdnsError::kUnsupported;
    }
    uint64_t operation_id = 0;
    {
      std::scoped_lock lock(state_->mutex);
      operation_id = state_->next_operation_id++;
    }
    auto state = std::make_shared<ResolutionState>(
        state_, std::move(service_info), std::move(callbacks));
    bool started = false;
    state_->io_thread->Invoke([&] {
      started = state->Start();
      if (started) {
        std::scoped_lock lock(state_->mutex);
        state_->resolutions.emplace(operation_id, state);
      }
    });
    if (!started) {
      return MdnsError::kNetworkUnavailable;
    }
    *resolution = std::make_unique<ResolutionOperation>(state_, operation_id);
    return MdnsError::kOk;
  }

 private:
  bool IsInitialized() const {
    std::scoped_lock lock(state_->mutex);
    return state_->initialized;
  }
  std::unique_ptr<SocketThread> owned_io_thread_;
  SocketThread* io_thread_ = nullptr;
  std::unique_ptr<TaskRunnerFactory> owned_task_runner_factory_;
  std::unique_ptr<TaskRunner> callback_runner_;
  std::shared_ptr<ManagerState> state_;
};

}  // namespace

std::unique_ptr<MdnsManager> CreatePlatformMdnsManager(
    MdnsManagerConfig config) {
  return std::make_unique<SocketThreadMdnsManager>(config);
}

}  // namespace mdns
}  // namespace net
}  // namespace base
}  // namespace ave
