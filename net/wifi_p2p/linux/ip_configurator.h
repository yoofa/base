/*
 * ip_configurator.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_LINUX_IP_CONFIGURATOR_H_
#define BASE_NET_WIFI_P2P_LINUX_IP_CONFIGURATOR_H_

#include <sys/types.h>

#include <memory>
#include <mutex>
#include <set>
#include <string>

#include "base/errors.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

struct GoIpConfig {
  std::string interface_name;
  std::string local_ip = "192.168.49.1";
  int prefix_len = 24;
  std::string dhcp_range_start = "192.168.49.2";
  std::string dhcp_range_end = "192.168.49.20";
};

// Abstract IP & DHCP configurator for the Linux P2P Group interface.
// Separated behind an interface so WifiP2pManager unit tests can verify GO/GC
// IP readiness, failure, and timeout behavior without root privileges or a real
// network interface.
class IpConfigurator {
 public:
  virtual ~IpConfigurator() = default;

  // Reads the hardware MAC address of `interface_name` ("aa:bb:cc:dd:ee:ff"),
  // or returns empty string if unavailable.
  virtual std::string GetInterfaceMacAddress(
      const std::string& interface_name) = 0;

  // Configures static GO IPv4 address via rtnetlink and launches dnsmasq bound
  // strictly to `config.interface_name`.
  virtual status_t StartGroupOwner(const GoIpConfig& config) = 0;

  // Checks whether the target peer has been assigned an IPv4 address by our
  // DHCP server (or neighbor table). Returns:
  //   - OK when both `*local_ip` and `*peer_ip` are populated
  //   - E_AGAIN when still waiting for DHCP completion
  //   - error status if the DHCP server process exited unexpectedly
  virtual status_t PollGroupOwnerAddresses(
      const std::set<std::string>& candidate_peer_macs,
      bool allow_single_client_fallback,
      std::string* local_ip,
      std::string* peer_ip) = 0;

  // Brings `interface_name` UP via rtnetlink and launches a system DHCP client
  // isolated from host default routes and DNS.
  virtual status_t StartGroupClient(const std::string& interface_name) = 0;

  // Checks whether DHCP client completed on `interface_name` and applies the
  // leased IPv4 address via rtnetlink without installing a default route.
  // Returns OK when `*local_ip` and `*peer_ip` (GO IP) are both confirmed,
  // E_AGAIN while pending, or an error status on process failure.
  virtual status_t PollGroupClientAddresses(
      const std::set<std::string>& candidate_go_macs,
      std::string* local_ip,
      std::string* peer_ip) = 0;

  // Terminates any spawned DHCP daemon/client, removes the IPv4 address added
  // to the P2P interface, and deletes temporary lease/hook files.
  virtual void Cleanup() = 0;
};

class LinuxIpConfigurator final : public IpConfigurator {
 public:
  LinuxIpConfigurator();
  ~LinuxIpConfigurator() override;

  LinuxIpConfigurator(const LinuxIpConfigurator&) = delete;
  LinuxIpConfigurator& operator=(const LinuxIpConfigurator&) = delete;

  std::string GetInterfaceMacAddress(
      const std::string& interface_name) override;
  status_t StartGroupOwner(const GoIpConfig& config) override;
  status_t PollGroupOwnerAddresses(
      const std::set<std::string>& candidate_peer_macs,
      bool allow_single_client_fallback,
      std::string* local_ip,
      std::string* peer_ip) override;
  status_t StartGroupClient(const std::string& interface_name) override;
  status_t PollGroupClientAddresses(
      const std::set<std::string>& candidate_go_macs,
      std::string* local_ip,
      std::string* peer_ip) override;
  void Cleanup() override;

 private:
  status_t CreateRuntimeDirLocked();
  void StopChildProcessLocked();
  void RemoveRuntimeDirLocked();
  bool IsChildAliveLocked();

  std::mutex mutex_;
  pid_t child_pid_ = -1;
  std::string runtime_dir_;
  std::string active_ifname_;
  std::string configured_local_ip_;
  int configured_prefix_len_ = 0;
  bool address_added_ = false;
  bool is_go_ = false;
};

std::unique_ptr<IpConfigurator> CreateDefaultIpConfigurator();

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_LINUX_IP_CONFIGURATOR_H_
