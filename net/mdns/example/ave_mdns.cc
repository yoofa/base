// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "base/net/ip_address.h"
#include "base/net/mdns/mdns_manager.h"

namespace {

using ave::base::net::IPAddress;
using ave::base::net::mdns::MdnsDiscovery;
using ave::base::net::mdns::MdnsDiscoveryCallbacks;
using ave::base::net::mdns::MdnsError;
using ave::base::net::mdns::MdnsManager;
using ave::base::net::mdns::MdnsNetworkScope;
using ave::base::net::mdns::MdnsRegistration;
using ave::base::net::mdns::MdnsRegistrationCallbacks;
using ave::base::net::mdns::MdnsServiceInfo;

enum class Mode { kDiscovery, kService };
constexpr std::string_view kDnsSdServicesType = "_services._dns-sd._udp.";
constexpr auto kDiscoveryDuration = std::chrono::seconds(2);

std::atomic<bool> g_running = true;

void HandleSignal(int /*signal*/) {
  g_running = false;
}

std::string ToManagerServiceType(std::string service_type) {
  constexpr std::string_view kLocalDomain = "local.";
  if (service_type.ends_with(kLocalDomain)) {
    service_type.resize(service_type.size() - kLocalDomain.size());
  }
  return service_type;
}

void PrintUsage(const char* program) {
  std::cerr
      << "Usage:\n"
      << "  " << program << " [--discovery]\n"
      << "  " << program
      << " --service _demo._tcp.local. [--hostname host] [--name instance]"
         " [--port 42424] [--address IP] [--txt key=value]\n\n"
      << "The first form enumerates DNS-SD service types for two seconds. The "
         "second form"
         " publishes a service, matching the upstream --service convention.\n"
      << "Raw --query and --dump modes are available from third_party "
         "mdns_example;"
         " they are intentionally outside the MdnsManager API.\n";
}

int RunService(MdnsManager* manager, MdnsServiceInfo service) {
  std::unique_ptr<MdnsRegistration> registration;
  MdnsRegistrationCallbacks callbacks;
  callbacks.on_registered = [](const MdnsServiceInfo& info) {
    std::cout << "Registered " << info.service_name << "." << info.service_type
              << info.domain << " on port " << info.port << "\n";
  };
  callbacks.on_unregistered = [](const MdnsServiceInfo& info) {
    std::cout << "Unregistered " << info.service_name << "."
              << info.service_type << info.domain << "\n";
  };
  const MdnsError error = manager->RegisterService(
      std::move(service), std::move(callbacks), &registration);
  if (error != MdnsError::kOk) {
    std::cerr << "RegisterService failed: " << static_cast<int>(error) << "\n";
    return 1;
  }
  std::cout << "Press Ctrl-C to stop.\n";
  while (g_running) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  registration->Stop();
  return 0;
}

int RunDiscovery(MdnsManager* manager) {
  MdnsDiscoveryCallbacks callbacks;
  callbacks.on_started = [](const std::string& type) {
    std::cout << "Browsing " << type << "local. for "
              << kDiscoveryDuration.count() << " seconds\n";
  };
  callbacks.on_service_found = [&](const MdnsServiceInfo& found) {
    std::cout << "Found service type " << found.service_type << found.domain
              << "\n";
  };

  std::unique_ptr<MdnsDiscovery> discovery;
  const MdnsError error = manager->StartDiscovery(
      std::string(kDnsSdServicesType), MdnsNetworkScope::AllInterfaces(),
      std::move(callbacks), &discovery);
  if (error != MdnsError::kOk) {
    std::cerr << "StartDiscovery failed: " << static_cast<int>(error) << "\n";
    return 1;
  }
  const auto deadline = std::chrono::steady_clock::now() + kDiscoveryDuration;
  while (g_running && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  discovery->Stop();
  return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
  Mode mode = Mode::kDiscovery;
  bool explicit_discovery = false;
  bool service_mode_requested = false;
  MdnsServiceInfo service;
  service.service_type = "_test-mdns._tcp.local.";
  service.service_name = "ave-mdns";
  service.port = 42424;

  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if (argument == "--discovery") {
      mode = Mode::kDiscovery;
      explicit_discovery = true;
    } else if (argument == "--service" && index + 1 < argc) {
      if (explicit_discovery) {
        std::cerr << "--service is only valid for service registration\n";
        return 2;
      }
      service.service_type = argv[++index];
      service_mode_requested = true;
    } else if (argument == "--name" && index + 1 < argc) {
      service.service_name = argv[++index];
    } else if (argument == "--hostname" && index + 1 < argc) {
      service.host_name = argv[++index];
      if (service.service_name == "ave-mdns") {
        service.service_name = service.host_name;
      }
    } else if (argument == "--port" && index + 1 < argc) {
      service.port =
          static_cast<uint16_t>(std::strtoul(argv[++index], nullptr, 10));
    } else if (argument == "--address" && index + 1 < argc) {
      IPAddress address;
      if (!ave::base::net::IPFromString(argv[++index], &address)) {
        std::cerr << "Invalid address\n";
        return 2;
      }
      service.addresses.push_back(address);
    } else if (argument == "--txt" && index + 1 < argc) {
      const std::string value = argv[++index];
      const size_t equals = value.find('=');
      const std::string key = value.substr(0, equals);
      const std::string text = equals == std::string::npos
                                   ? std::string()
                                   : value.substr(equals + 1);
      service.txt_records[key] = {text.begin(), text.end()};
    } else if (argument == "--query" || argument == "--dump") {
      std::cerr << argument
                << " is not a MdnsManager operation; use mdns_example for raw "
                   "diagnostics.\n";
      return 2;
    } else {
      PrintUsage(argv[0]);
      return 2;
    }
  }
  if (service_mode_requested && !explicit_discovery) {
    mode = Mode::kService;
  }
  service.service_type = ToManagerServiceType(std::move(service.service_type));

  std::signal(SIGINT, HandleSignal);
  std::signal(SIGTERM, HandleSignal);
  auto manager = MdnsManager::Create({});
  if (manager->Initialize() != MdnsError::kOk) {
    std::cerr << "Failed to initialize MdnsManager\n";
    return 1;
  }
  const int result = mode == Mode::kService
                         ? RunService(manager.get(), std::move(service))
                         : RunDiscovery(manager.get());
  manager->Deinitialize();
  return result;
}
