// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#include "base/net/mdns/mdns_manager.h"

#include <algorithm>
#include <cctype>
#include <string_view>

#include "base/net/mdns/mdns_manager_platform.h"

namespace ave::base::net::mdns {
namespace {

constexpr std::string_view kLocalDomain = "local.";
constexpr std::string_view kDnsSdServicesType = "_services._dns-sd._udp.";

bool IsServiceLabel(const std::string& label) {
  return label.size() >= 2 && label.starts_with("_") &&
         std::all_of(label.begin() + 1, label.end(), [](unsigned char c) {
           return std::isalnum(c) || c == '-';
         });
}

}  // namespace

MdnsNetworkScope MdnsNetworkScope::AllInterfaces() {
  return {};
}

MdnsNetworkScope MdnsNetworkScope::InterfaceIndex(uint32_t interface_index) {
  return {.kind = MdnsNetworkScopeKind::kInterfaceIndex,
          .interface_index = interface_index,
          .android_network_handle = 0};
}

MdnsNetworkScope MdnsNetworkScope::AndroidNetworkHandle(
    uint64_t network_handle) {
  return {.kind = MdnsNetworkScopeKind::kAndroidNetworkHandle,
          .interface_index = 0,
          .android_network_handle = network_handle};
}

MdnsError NormalizeMdnsServiceInfo(MdnsServiceInfo* service_info,
                                   bool require_endpoint) {
  if (!service_info) {
    return MdnsError::kInvalidArgument;
  }
  if (service_info->domain.empty()) {
    service_info->domain = kLocalDomain;
  }
  if (service_info->domain != kLocalDomain ||
      service_info->service_type.empty() ||
      service_info->service_type.size() > 255) {
    return MdnsError::kInvalidArgument;
  }
  if (!service_info->service_type.ends_with(".")) {
    service_info->service_type += '.';
  }
  const bool is_dns_sd_services_type =
      service_info->service_type == kDnsSdServicesType;
  const size_t first_dot = service_info->service_type.find('.');
  const size_t second_dot = service_info->service_type.find('.', first_dot + 1);
  if (!is_dns_sd_services_type &&
      (first_dot == std::string::npos || first_dot == 0 ||
       second_dot != service_info->service_type.size() - 1)) {
    return MdnsError::kInvalidArgument;
  }
  const std::string label = service_info->service_type.substr(0, first_dot);
  const std::string transport = service_info->service_type.substr(
      first_dot + 1, second_dot - first_dot - 1);
  if ((!is_dns_sd_services_type &&
       (!IsServiceLabel(label) ||
        (transport != "_tcp" && transport != "_udp"))) ||
      service_info->service_name.size() > 63 ||
      service_info->host_name.size() > 255 ||
      (require_endpoint &&
       (service_info->service_name.empty() || service_info->port == 0))) {
    return MdnsError::kInvalidArgument;
  }
  if ((service_info->network_scope.kind ==
           MdnsNetworkScopeKind::kInterfaceIndex &&
       service_info->network_scope.interface_index == 0) ||
      (service_info->network_scope.kind ==
           MdnsNetworkScopeKind::kAndroidNetworkHandle &&
       service_info->network_scope.android_network_handle == 0)) {
    return MdnsError::kInvalidArgument;
  }
  return MdnsError::kOk;
}

std::unique_ptr<MdnsManager> MdnsManager::Create(MdnsManagerConfig config) {
  return CreatePlatformMdnsManager(config);
}

}  // namespace ave::base::net::mdns
