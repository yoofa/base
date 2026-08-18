// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
#ifndef BASE_NET_MDNS_MDNS_MANAGER_H_
#define BASE_NET_MDNS_MDNS_MANAGER_H_

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/net/ip_address.h"

namespace ave {
namespace base {
class TaskRunnerFactory;
namespace net {
class SocketThread;
namespace mdns {

enum class MdnsError {
  kOk = 0,
  kInvalidArgument,
  kNotInitialized,
  kAlreadyActive,
  kLimitReached,
  kUnsupported,
  kPermissionDenied,
  kNetworkUnavailable,
  kNameConflict,
  kTimeout,
  kInternal,
};

enum class MdnsNetworkScopeKind {
  kAllInterfaces,
  kInterfaceIndex,
  kAndroidNetworkHandle,
};

struct MdnsNetworkScope {
  MdnsNetworkScopeKind kind = MdnsNetworkScopeKind::kAllInterfaces;
  uint32_t interface_index = 0;
  uint64_t android_network_handle = 0;
  static MdnsNetworkScope AllInterfaces();
  static MdnsNetworkScope InterfaceIndex(uint32_t interface_index);
  static MdnsNetworkScope AndroidNetworkHandle(uint64_t network_handle);
};

struct MdnsServiceInfo {
  std::string service_name;
  std::string service_type;
  std::string domain;
  std::string host_name;
  std::vector<IPAddress> addresses;
  uint16_t port = 0;
  std::map<std::string, std::vector<uint8_t>> txt_records;
  MdnsNetworkScope network_scope;
};

MdnsError NormalizeMdnsServiceInfo(MdnsServiceInfo* service_info,
                                   bool require_endpoint);

struct MdnsManagerConfig {
  // Linux mDNS is registered with this application's shared network reactor.
  // When null, the Linux implementation creates and owns a SocketThread.
  // Android ignores this field because NsdManager owns its sockets.
  SocketThread* io_thread = nullptr;

  // Used once to create the manager's private callback TaskRunner. The caller
  // retains ownership and may omit it to use the default factory.
  TaskRunnerFactory* task_runner_factory = nullptr;
};

struct MdnsRegistrationCallbacks {
  std::function<void(const MdnsServiceInfo&)> on_registered;
  std::function<void(const MdnsServiceInfo&, MdnsError)> on_registration_failed;
  std::function<void(const MdnsServiceInfo&)> on_unregistered;
  std::function<void(const MdnsServiceInfo&, MdnsError)>
      on_unregistration_failed;
};

struct MdnsDiscoveryCallbacks {
  std::function<void(const std::string&)> on_started;
  std::function<void(const std::string&, MdnsError)> on_start_failed;
  std::function<void(const MdnsServiceInfo&)> on_service_found;
  std::function<void(const MdnsServiceInfo&)> on_service_lost;
  std::function<void(const std::string&)> on_stopped;
  std::function<void(const std::string&, MdnsError)> on_stop_failed;
};

struct MdnsResolveCallbacks {
  std::function<void(const MdnsServiceInfo&)> on_resolved;
  std::function<void(const MdnsServiceInfo&, MdnsError)> on_failed;
};

class MdnsOperation {
 public:
  virtual ~MdnsOperation() = default;
  virtual void Stop() = 0;
  virtual bool is_active() const = 0;
};
using MdnsRegistration = MdnsOperation;
using MdnsDiscovery = MdnsOperation;
using MdnsResolution = MdnsOperation;

class MdnsManager {
 public:
  // Creates the implementation selected for the current build platform.
  // Linux uses the supplied I/O reactor or creates a private one when omitted.
  static std::unique_ptr<MdnsManager> Create(MdnsManagerConfig config);
  virtual ~MdnsManager() = default;
  virtual MdnsError Initialize() = 0;
  virtual void Deinitialize() = 0;
  virtual MdnsError RegisterService(
      MdnsServiceInfo service_info,
      MdnsRegistrationCallbacks callbacks,
      std::unique_ptr<MdnsRegistration>* registration) = 0;
  virtual MdnsError StartDiscovery(
      std::string service_type,
      MdnsNetworkScope network_scope,
      MdnsDiscoveryCallbacks callbacks,
      std::unique_ptr<MdnsDiscovery>* discovery) = 0;
  virtual MdnsError ResolveService(
      MdnsServiceInfo service_info,
      MdnsResolveCallbacks callbacks,
      std::unique_ptr<MdnsResolution>* resolution) = 0;
};

}  // namespace mdns
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_MDNS_MDNS_MANAGER_H_
