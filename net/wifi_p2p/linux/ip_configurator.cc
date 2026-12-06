/*
 * ip_configurator.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/linux/ip_configurator.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_addr.h>
#include <linux/if_link.h>
#include <linux/neighbour.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "base/net/ip_address.h"
#include "base/net/wifi_p2p/wifi_p2p_types.h"
#include "base/unique_fd.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

namespace {

std::atomic<uint64_t> g_runtime_counter{0};

std::string FindExecutable(const std::vector<std::string>& names) {
  static constexpr std::array<const char*, 6> kSearchDirs = {
      "/usr/sbin", "/sbin",           "/usr/bin",
      "/bin",      "/usr/local/sbin", "/usr/local/bin",
  };
  for (const auto& name : names) {
    for (const char* dir : kSearchDirs) {
      std::string path = std::string(dir) + "/" + name;
      if (access(path.c_str(), X_OK) == 0) {
        return path;
      }
    }
  }
  return "";
}

std::string PrefixLenToNetmask(int prefix_len) {
  if (prefix_len <= 0) {
    return "0.0.0.0";
  }
  if (prefix_len >= 32) {
    return "255.255.255.255";
  }
  uint32_t mask = (~0U) << (32 - prefix_len);
  struct in_addr addr{};
  addr.s_addr = htonl(mask);
  std::array<char, INET_ADDRSTRLEN> buf{};
  inet_ntop(AF_INET, &addr, buf.data(), buf.size());
  return {buf.data()};
}

int NetmaskToPrefixLen(const std::string& mask_str) {
  IPAddress ip;
  if (!IPFromString(mask_str, &ip) || ip.family() != AF_INET) {
    return 24;
  }
  return CountIPMaskBits(ip);
}

bool IsValidIpv4(const std::string& str, struct in_addr* out = nullptr) {
  struct in_addr tmp{};
  if (inet_pton(AF_INET, str.c_str(), &tmp) != 1) {
    return false;
  }
  if (tmp.s_addr == 0 || tmp.s_addr == htonl(INADDR_LOOPBACK)) {
    return false;
  }
  if (out) {
    *out = tmp;
  }
  return true;
}

std::string FormatMacBytes(const uint8_t* mac) {
  std::array<char, 18> buf{};
  std::snprintf(buf.data(), buf.size(), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0],
                mac[1], mac[2], mac[3], mac[4], mac[5]);
  return {buf.data()};
}

unique_fd OpenRtNetlinkSocket() {
  int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
  if (fd < 0) {
    return {};
  }
  struct timeval tv{};
  tv.tv_sec = 2;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  struct sockaddr_nl local{};
  local.nl_family = AF_NETLINK;
  if (bind(fd, reinterpret_cast<struct sockaddr*>(&local), sizeof(local)) < 0) {
    close(fd);
    return {};
  }
  return unique_fd(fd);
}

void AddRtAttr(struct nlmsghdr* nlh,
               size_t maxlen,
               int type,
               const void* data,
               size_t alen) {
  size_t len = RTA_LENGTH(alen);
  size_t aligned_nlmsg = NLMSG_ALIGN(nlh->nlmsg_len);
  if (aligned_nlmsg + RTA_ALIGN(len) > maxlen) {
    return;
  }
  auto* rta = reinterpret_cast<struct rtattr*>(reinterpret_cast<char*>(nlh) +
                                               aligned_nlmsg);
  rta->rta_type = static_cast<uint16_t>(type);
  rta->rta_len = static_cast<uint16_t>(len);
  if (alen > 0 && data) {
    std::memcpy(RTA_DATA(rta), data, alen);
  }
  nlh->nlmsg_len = static_cast<uint32_t>(aligned_nlmsg + RTA_ALIGN(len));
}

status_t SendNetlinkAndWaitAck(int fd, struct nlmsghdr* nlh) {
  struct sockaddr_nl nladdr{};
  nladdr.nl_family = AF_NETLINK;
  if (sendto(fd, nlh, nlh->nlmsg_len, 0,
             reinterpret_cast<struct sockaddr*>(&nladdr), sizeof(nladdr)) < 0) {
    int err = errno;
    return (err == EPERM || err == EACCES) ? PERMISSION_DENIED : -err;
  }

  std::vector<char> buf(8192);
  while (true) {
    ssize_t len = recv(fd, buf.data(), buf.size(), 0);
    if (len < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -errno;
    }
    if (len == 0) {
      return DEAD_OBJECT;
    }
    for (auto* h = reinterpret_cast<struct nlmsghdr*>(buf.data());
         NLMSG_OK(h, static_cast<uint32_t>(len)); h = NLMSG_NEXT(h, len)) {
      if (h->nlmsg_seq != nlh->nlmsg_seq) {
        continue;
      }
      if (h->nlmsg_type == NLMSG_ERROR) {
        auto* err = reinterpret_cast<struct nlmsgerr*>(NLMSG_DATA(h));
        if (err->error == 0) {
          return OK;
        }
        int pos_err = -err->error;
        if (pos_err == EPERM || pos_err == EACCES) {
          return PERMISSION_DENIED;
        }
        return err->error;
      }
      if (h->nlmsg_type == NLMSG_DONE) {
        return OK;
      }
    }
  }
}

status_t NetlinkBringInterfaceUp(int ifindex) {
  unique_fd fd = OpenRtNetlinkSocket();
  if (fd.get() < 0) {
    return PERMISSION_DENIED;
  }

  struct {
    struct nlmsghdr nlh;
    struct ifinfomsg ifi;
  } req{};

  req.nlh.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
  req.nlh.nlmsg_type = RTM_NEWLINK;
  req.nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK;
  req.nlh.nlmsg_seq = 1;
  req.ifi.ifi_family = AF_UNSPEC;
  req.ifi.ifi_index = ifindex;
  req.ifi.ifi_flags = IFF_UP;
  req.ifi.ifi_change = IFF_UP;

  return SendNetlinkAndWaitAck(fd.get(), &req.nlh);
}

status_t NetlinkModifyIpv4Address(int ifindex,
                                  const std::string& ip_str,
                                  int prefix_len,
                                  bool add) {
  struct in_addr addr{};
  if (!IsValidIpv4(ip_str, &addr) || prefix_len <= 0 || prefix_len > 32) {
    return BAD_VALUE;
  }

  unique_fd fd = OpenRtNetlinkSocket();
  if (fd.get() < 0) {
    return PERMISSION_DENIED;
  }

  struct {
    struct nlmsghdr nlh;
    struct ifaddrmsg ifa;
    std::array<char, 128> attrbuf;
  } req{};

  req.nlh.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifaddrmsg));
  req.nlh.nlmsg_type = add ? RTM_NEWADDR : RTM_DELADDR;
  req.nlh.nlmsg_flags =
      NLM_F_REQUEST | NLM_F_ACK | (add ? (NLM_F_CREATE | NLM_F_REPLACE) : 0);
  req.nlh.nlmsg_seq = 2;
  req.ifa.ifa_family = AF_INET;
  req.ifa.ifa_prefixlen = static_cast<uint8_t>(prefix_len);
  req.ifa.ifa_scope = RT_SCOPE_UNIVERSE;
  req.ifa.ifa_index = static_cast<uint32_t>(ifindex);

  AddRtAttr(&req.nlh, sizeof(req), IFA_LOCAL, &addr, sizeof(addr));
  AddRtAttr(&req.nlh, sizeof(req), IFA_ADDRESS, &addr, sizeof(addr));
  if (add && prefix_len < 32) {
    uint32_t mask = (~0U) << (32 - prefix_len);
    struct in_addr bcast{};
    bcast.s_addr = addr.s_addr | htonl(~mask);
    AddRtAttr(&req.nlh, sizeof(req), IFA_BROADCAST, &bcast, sizeof(bcast));
  }

  status_t st = SendNetlinkAndWaitAck(fd.get(), &req.nlh);
  if (add && st == -EEXIST) {
    return OK;
  }
  if (!add && (st == -EADDRNOTAVAIL || st == -ENODEV || st == -ESRCH)) {
    return OK;
  }
  return st;
}

std::string NetlinkGetInterfaceMac(int ifindex) {
  unique_fd fd = OpenRtNetlinkSocket();
  if (fd.get() < 0) {
    return "";
  }

  struct {
    struct nlmsghdr nlh;
    struct ifinfomsg ifi;
  } req{};
  req.nlh.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifinfomsg));
  req.nlh.nlmsg_type = RTM_GETLINK;
  req.nlh.nlmsg_flags = NLM_F_REQUEST;
  req.nlh.nlmsg_seq = 3;
  req.ifi.ifi_family = AF_UNSPEC;
  req.ifi.ifi_index = ifindex;

  struct sockaddr_nl nladdr{};
  nladdr.nl_family = AF_NETLINK;
  if (sendto(fd.get(), &req, req.nlh.nlmsg_len, 0,
             reinterpret_cast<struct sockaddr*>(&nladdr), sizeof(nladdr)) < 0) {
    return "";
  }

  std::vector<char> buf(8192);
  ssize_t len = recv(fd.get(), buf.data(), buf.size(), 0);
  if (len <= 0) {
    return "";
  }
  for (auto* h = reinterpret_cast<struct nlmsghdr*>(buf.data());
       NLMSG_OK(h, static_cast<uint32_t>(len)); h = NLMSG_NEXT(h, len)) {
    if (h->nlmsg_type == RTM_NEWLINK) {
      auto* ifi = reinterpret_cast<struct ifinfomsg*>(NLMSG_DATA(h));
      if (ifi->ifi_index != ifindex) {
        continue;
      }
      int attr_len = static_cast<int>(IFLA_PAYLOAD(h));
      for (auto* rta = IFLA_RTA(ifi); RTA_OK(rta, attr_len);
           rta = RTA_NEXT(rta, attr_len)) {
        if (rta->rta_type == IFLA_ADDRESS && RTA_PAYLOAD(rta) == 6) {
          return FormatMacBytes(
              reinterpret_cast<const uint8_t*>(RTA_DATA(rta)));
        }
      }
    }
  }
  return "";
}

bool NetlinkQueryIpv4Address(int ifindex, std::string* out_ip) {
  unique_fd fd = OpenRtNetlinkSocket();
  if (fd.get() < 0) {
    return false;
  }

  struct {
    struct nlmsghdr nlh;
    struct ifaddrmsg ifa;
  } req{};
  req.nlh.nlmsg_len = NLMSG_LENGTH(sizeof(struct ifaddrmsg));
  req.nlh.nlmsg_type = RTM_GETADDR;
  req.nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
  req.nlh.nlmsg_seq = 4;
  req.ifa.ifa_family = AF_INET;

  struct sockaddr_nl nladdr{};
  nladdr.nl_family = AF_NETLINK;
  if (sendto(fd.get(), &req, req.nlh.nlmsg_len, 0,
             reinterpret_cast<struct sockaddr*>(&nladdr), sizeof(nladdr)) < 0) {
    return false;
  }

  std::vector<char> buf(16384);
  while (true) {
    ssize_t len = recv(fd.get(), buf.data(), buf.size(), 0);
    if (len <= 0) {
      return false;
    }
    for (auto* h = reinterpret_cast<struct nlmsghdr*>(buf.data());
         NLMSG_OK(h, static_cast<uint32_t>(len)); h = NLMSG_NEXT(h, len)) {
      if (h->nlmsg_type == NLMSG_DONE) {
        return false;
      }
      if (h->nlmsg_type == NLMSG_ERROR) {
        return false;
      }
      if (h->nlmsg_type == RTM_NEWADDR) {
        auto* ifa = reinterpret_cast<struct ifaddrmsg*>(NLMSG_DATA(h));
        if (std::cmp_not_equal(ifa->ifa_index, ifindex) ||
            ifa->ifa_scope != RT_SCOPE_UNIVERSE) {
          continue;
        }
        int attr_len = static_cast<int>(IFA_PAYLOAD(h));
        for (auto* rta = IFA_RTA(ifa); RTA_OK(rta, attr_len);
             rta = RTA_NEXT(rta, attr_len)) {
          if ((rta->rta_type == IFA_LOCAL || rta->rta_type == IFA_ADDRESS) &&
              RTA_PAYLOAD(rta) == sizeof(struct in_addr)) {
            std::array<char, INET_ADDRSTRLEN> ip_buf{};
            inet_ntop(AF_INET, RTA_DATA(rta), ip_buf.data(), ip_buf.size());
            if (IsValidIpv4(ip_buf.data())) {
              *out_ip = ip_buf.data();
              return true;
            }
          }
        }
      }
    }
  }
}

bool NetlinkQueryNeighborIp(int ifindex,
                            const std::set<std::string>& macs,
                            const std::string& exclude_ip,
                            bool allow_any_single,
                            std::string* out_ip) {
  unique_fd fd = OpenRtNetlinkSocket();
  if (fd.get() < 0) {
    return false;
  }

  struct {
    struct nlmsghdr nlh;
    struct ndmsg ndm;
  } req{};
  req.nlh.nlmsg_len = NLMSG_LENGTH(sizeof(struct ndmsg));
  req.nlh.nlmsg_type = RTM_GETNEIGH;
  req.nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
  req.nlh.nlmsg_seq = 5;
  req.ndm.ndm_family = AF_INET;

  struct sockaddr_nl nladdr{};
  nladdr.nl_family = AF_NETLINK;
  if (sendto(fd.get(), &req, req.nlh.nlmsg_len, 0,
             reinterpret_cast<struct sockaddr*>(&nladdr), sizeof(nladdr)) < 0) {
    return false;
  }

  constexpr uint16_t kValidStates =
      NUD_REACHABLE | NUD_STALE | NUD_DELAY | NUD_PROBE | NUD_PERMANENT;
  std::vector<std::string> fallback_ips;
  std::vector<char> buf(16384);
  bool done = false;
  while (!done) {
    ssize_t len = recv(fd.get(), buf.data(), buf.size(), 0);
    if (len <= 0) {
      break;
    }
    for (auto* h = reinterpret_cast<struct nlmsghdr*>(buf.data());
         NLMSG_OK(h, static_cast<uint32_t>(len)); h = NLMSG_NEXT(h, len)) {
      if (h->nlmsg_type == NLMSG_DONE || h->nlmsg_type == NLMSG_ERROR) {
        done = true;
        break;
      }
      if (h->nlmsg_type != RTM_NEWNEIGH) {
        continue;
      }
      auto* ndm = reinterpret_cast<struct ndmsg*>(NLMSG_DATA(h));
      if (ndm->ndm_ifindex != ifindex || (ndm->ndm_state & kValidStates) == 0) {
        continue;
      }

      std::string dst_ip;
      std::string ll_mac;
      int attr_len =
          static_cast<int>(h->nlmsg_len - NLMSG_SPACE(sizeof(struct ndmsg)));
      for (auto* rta = reinterpret_cast<struct rtattr*>(
               reinterpret_cast<char*>(ndm) +
               NLMSG_ALIGN(sizeof(struct ndmsg)));
           RTA_OK(rta, attr_len); rta = RTA_NEXT(rta, attr_len)) {
        if (rta->rta_type == NDA_DST &&
            RTA_PAYLOAD(rta) == sizeof(struct in_addr)) {
          std::array<char, INET_ADDRSTRLEN> ip_buf{};
          inet_ntop(AF_INET, RTA_DATA(rta), ip_buf.data(), ip_buf.size());
          dst_ip = ip_buf.data();
        } else if (rta->rta_type == NDA_LLADDR && RTA_PAYLOAD(rta) == 6) {
          ll_mac =
              FormatMacBytes(reinterpret_cast<const uint8_t*>(RTA_DATA(rta)));
        }
      }

      if (!IsValidIpv4(dst_ip) || dst_ip == exclude_ip || ll_mac.empty() ||
          ll_mac == "00:00:00:00:00:00") {
        continue;
      }
      if (macs.count(ll_mac) > 0) {
        *out_ip = dst_ip;
        return true;
      }
      fallback_ips.push_back(dst_ip);
    }
  }

  if (allow_any_single && fallback_ips.size() == 1) {
    *out_ip = fallback_ips.front();
    return true;
  }
  return false;
}

pid_t SpawnProcess(const std::vector<std::string>& args) {
  if (args.empty()) {
    return -1;
  }
  pid_t pid = fork();
  if (pid < 0) {
    return -1;
  }
  if (pid == 0) {
    // Ensure child terminates automatically if parent dies unexpectedly.
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      dup2(devnull, STDERR_FILENO);
      if (devnull > 2) {
        close(devnull);
      }
    }
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 1024) {
      max_fd = 1024;
    }
    for (int fd = 3; fd < max_fd; ++fd) {
      close(fd);
    }

    std::vector<std::string> mutable_args = args;
    std::vector<char*> argv;
    argv.reserve(mutable_args.size() + 1);
    for (auto& s : mutable_args) {
      argv.push_back(s.data());
    }
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  return pid;
}

bool WriteHookScript(const std::string& hook_path,
                     const std::string& lease_info_path) {
  std::ofstream ofs(hook_path, std::ios::out | std::ios::trunc);
  if (!ofs.is_open()) {
    return false;
  }
  // Handles dhclient, dhcpcd, and udhcpc environment conventions without
  // modifying host default routes or /etc/resolv.conf.
  ofs << "#!/bin/sh\n"
      << "OUT=\"" << lease_info_path << "\"\n"
      << "ACTION=\"${reason:-$1}\"\n"
      << "case \"$ACTION\" in\n"
      << "  BOUND|RENEW|REBIND|REBOOT|CARRIER|bound|renew)\n"
      << "    LOCAL_IP=\"${new_ip_address:-$ip}\"\n"
      << "    SUBNET=\"${new_subnet_mask:-$subnet}\"\n"
      << "    PREFIX=\"${new_cidr:-$mask}\"\n"
      << "    SERVER_ID=\"${new_dhcp_server_identifier:-$serverid}\"\n"
      << "    ROUTERS=\"${new_routers:-$router}\"\n"
      << "    FIRST_ROUTER=${ROUTERS%% *}\n"
      << "    PEER_IP=\"${SERVER_ID:-$FIRST_ROUTER}\"\n"
      << "    if [ -n \"$LOCAL_IP\" ]; then\n"
      << "      {\n"
      << "        echo \"local_ip=$LOCAL_IP\"\n"
      << "        echo \"subnet_mask=$SUBNET\"\n"
      << "        echo \"prefix_len=$PREFIX\"\n"
      << "        echo \"peer_ip=$PEER_IP\"\n"
      << "      } > \"${OUT}.tmp\" && mv \"${OUT}.tmp\" \"$OUT\"\n"
      << "    fi\n"
      << "    ;;\n"
      << "esac\n"
      << "exit 0\n";
  ofs.close();
  return chmod(hook_path.c_str(), S_IRWXU) == 0;
}

}  // namespace

LinuxIpConfigurator::LinuxIpConfigurator() = default;

LinuxIpConfigurator::~LinuxIpConfigurator() {
  Cleanup();
}

std::string LinuxIpConfigurator::GetInterfaceMacAddress(
    const std::string& interface_name) {
  unsigned int ifindex = if_nametoindex(interface_name.c_str());
  if (ifindex == 0) {
    return "";
  }
  return NetlinkGetInterfaceMac(static_cast<int>(ifindex));
}

status_t LinuxIpConfigurator::CreateRuntimeDirLocked() {
  uint64_t id = ++g_runtime_counter;
  runtime_dir_ =
      "/tmp/ave_p2p_" + std::to_string(getpid()) + "_" + std::to_string(id);
  if (mkdir(runtime_dir_.c_str(), S_IRWXU) != 0) {
    runtime_dir_.clear();
    return PERMISSION_DENIED;
  }
  return OK;
}

bool LinuxIpConfigurator::IsChildAliveLocked() {
  if (child_pid_ <= 0) {
    return false;
  }
  int status = 0;
  pid_t ret = waitpid(child_pid_, &status, WNOHANG);
  if (ret == 0) {
    return true;
  }
  if (ret == child_pid_) {
    child_pid_ = -1;
    return false;
  }
  return false;
}

void LinuxIpConfigurator::StopChildProcessLocked() {
  if (child_pid_ <= 0) {
    return;
  }
  kill(child_pid_, SIGTERM);
  for (int i = 0; i < 20; ++i) {
    int status = 0;
    pid_t ret = waitpid(child_pid_, &status, WNOHANG);
    if (ret == child_pid_ || (ret < 0 && errno != EINTR)) {
      child_pid_ = -1;
      return;
    }
    usleep(15 * 1000);
  }
  kill(child_pid_, SIGKILL);
  int status = 0;
  waitpid(child_pid_, &status, 0);
  child_pid_ = -1;
}

void LinuxIpConfigurator::RemoveRuntimeDirLocked() {
  if (runtime_dir_.empty()) {
    return;
  }
  static constexpr std::array<const char*, 6> kKnownFiles = {
      "dnsmasq.leases",    "dnsmasq.pid",           "dhcp_hook.sh",
      "client_lease.info", "client_lease.info.tmp", "dhclient.leases",
  };
  for (const char* file : kKnownFiles) {
    std::string path = runtime_dir_ + "/" + file;
    unlink(path.c_str());
  }
  rmdir(runtime_dir_.c_str());
  runtime_dir_.clear();
}

status_t LinuxIpConfigurator::StartGroupOwner(const GoIpConfig& config) {
  if (config.interface_name.empty() || !IsValidIpv4(config.local_ip) ||
      !IsValidIpv4(config.dhcp_range_start) ||
      !IsValidIpv4(config.dhcp_range_end) || config.prefix_len <= 0 ||
      config.prefix_len >= 31) {
    return BAD_VALUE;
  }

  Cleanup();
  std::scoped_lock lock(mutex_);

  std::string dnsmasq_bin = FindExecutable({"dnsmasq"});
  if (dnsmasq_bin.empty()) {
    AVE_LOG(LS_ERROR) << "dnsmasq binary not found on system";
    return NAME_NOT_FOUND;
  }

  unsigned int ifindex = if_nametoindex(config.interface_name.c_str());
  if (ifindex == 0) {
    AVE_LOG(LS_ERROR) << "P2P group interface does not exist: "
                      << config.interface_name;
    return NAME_NOT_FOUND;
  }

  status_t st = NetlinkBringInterfaceUp(static_cast<int>(ifindex));
  if (st != OK) {
    AVE_LOG(LS_ERROR) << "Failed to bring interface UP: "
                      << config.interface_name << " status=" << st;
    return st;
  }

  st = NetlinkModifyIpv4Address(static_cast<int>(ifindex), config.local_ip,
                                config.prefix_len, /*add=*/true);
  if (st != OK) {
    AVE_LOG(LS_ERROR) << "Failed to assign GO IP " << config.local_ip << " on "
                      << config.interface_name << " status=" << st;
    return st;
  }

  active_ifname_ = config.interface_name;
  configured_local_ip_ = config.local_ip;
  configured_prefix_len_ = config.prefix_len;
  address_added_ = true;
  is_go_ = true;

  st = CreateRuntimeDirLocked();
  if (st != OK) {
    NetlinkModifyIpv4Address(static_cast<int>(ifindex), config.local_ip,
                             config.prefix_len, /*add=*/false);
    address_added_ = false;
    return st;
  }

  std::string lease_file = runtime_dir_ + "/dnsmasq.leases";
  std::string pid_file = runtime_dir_ + "/dnsmasq.pid";
  std::string netmask = PrefixLenToNetmask(config.prefix_len);
  std::string dhcp_range = config.dhcp_range_start + "," +
                           config.dhcp_range_end + "," + netmask + ",12h";

  std::vector<std::string> args = {
      dnsmasq_bin,
      "--keep-in-foreground",
      "--no-resolv",
      "--no-hosts",
      "--port=0",
      "--interface=" + config.interface_name,
      "--bind-interfaces",
      "--except-interface=lo",
      "--dhcp-range=" + dhcp_range,
      "--dhcp-option=3," + config.local_ip,
      "--dhcp-option=6",
      "--dhcp-leasefile=" + lease_file,
      "--pid-file=" + pid_file,
  };

  child_pid_ = SpawnProcess(args);
  if (child_pid_ <= 0) {
    AVE_LOG(LS_ERROR) << "Failed to spawn dnsmasq for "
                      << config.interface_name;
    RemoveRuntimeDirLocked();
    NetlinkModifyIpv4Address(static_cast<int>(ifindex), config.local_ip,
                             config.prefix_len, /*add=*/false);
    address_added_ = false;
    return FAILED_TRANSACTION;
  }

  AVE_LOG(LS_INFO) << "Started GO DHCP server (dnsmasq pid=" << child_pid_
                   << ") on " << config.interface_name
                   << " local_ip=" << config.local_ip;
  return OK;
}

status_t LinuxIpConfigurator::PollGroupOwnerAddresses(
    const std::set<std::string>& candidate_peer_macs,
    bool allow_single_client_fallback,
    std::string* local_ip,
    std::string* peer_ip) {
  std::scoped_lock lock(mutex_);
  if (!is_go_ || active_ifname_.empty()) {
    return NO_INIT;
  }
  if (!IsChildAliveLocked()) {
    AVE_LOG(LS_ERROR) << "dnsmasq exited unexpectedly on " << active_ifname_;
    return DEAD_OBJECT;
  }

  if (local_ip) {
    *local_ip = configured_local_ip_;
  }

  std::set<std::string> norm_macs;
  for (const auto& m : candidate_peer_macs) {
    std::string norm;
    if (NormalizeMacAddress(m, &norm)) {
      norm_macs.insert(norm);
    }
  }

  // 1. Check dnsmasq lease file: <expiry> <mac> <ip> <hostname> <client_id>
  std::string lease_file = runtime_dir_ + "/dnsmasq.leases";
  std::ifstream ifs(lease_file);
  std::vector<std::string> all_leased_ips;
  if (ifs.is_open()) {
    std::string line;
    while (std::getline(ifs, line)) {
      std::istringstream iss(line);
      std::string expiry;
      std::string mac;
      std::string ip;
      if (!(iss >> expiry >> mac >> ip)) {
        continue;
      }
      std::string norm_mac;
      if (!NormalizeMacAddress(mac, &norm_mac) || !IsValidIpv4(ip) ||
          ip == configured_local_ip_) {
        continue;
      }
      if (norm_macs.count(norm_mac) > 0) {
        if (peer_ip) {
          *peer_ip = ip;
        }
        return OK;
      }
      all_leased_ips.push_back(ip);
    }
  }

  if (allow_single_client_fallback && all_leased_ips.size() == 1) {
    if (peer_ip) {
      *peer_ip = all_leased_ips.front();
    }
    return OK;
  }

  // 2. Fallback to kernel ARP / neighbor cache on the P2P interface.
  unsigned int ifindex = if_nametoindex(active_ifname_.c_str());
  if (ifindex != 0) {
    std::string neigh_ip;
    if (NetlinkQueryNeighborIp(static_cast<int>(ifindex), norm_macs,
                               configured_local_ip_,
                               allow_single_client_fallback, &neigh_ip)) {
      if (peer_ip) {
        *peer_ip = neigh_ip;
      }
      return OK;
    }
  }

  return E_AGAIN;
}

status_t LinuxIpConfigurator::StartGroupClient(
    const std::string& interface_name) {
  if (interface_name.empty()) {
    return BAD_VALUE;
  }

  Cleanup();
  std::scoped_lock lock(mutex_);

  unsigned int ifindex = if_nametoindex(interface_name.c_str());
  if (ifindex == 0) {
    return NAME_NOT_FOUND;
  }

  status_t st = NetlinkBringInterfaceUp(static_cast<int>(ifindex));
  if (st != OK) {
    return st;
  }

  st = CreateRuntimeDirLocked();
  if (st != OK) {
    return st;
  }

  std::string hook_path = runtime_dir_ + "/dhcp_hook.sh";
  std::string lease_info_path = runtime_dir_ + "/client_lease.info";
  if (!WriteHookScript(hook_path, lease_info_path)) {
    RemoveRuntimeDirLocked();
    return FAILED_TRANSACTION;
  }

  std::vector<std::string> args;
  std::string dhclient_bin = FindExecutable({"dhclient"});
  std::string dhcpcd_bin = FindExecutable({"dhcpcd"});
  std::string udhcpc_bin = FindExecutable({"udhcpc"});

  if (!dhclient_bin.empty()) {
    args = {
        dhclient_bin, "-4",      "-d",
        "--no-pid",   "-lf",     runtime_dir_ + "/dhclient.leases",
        "-sf",        hook_path, interface_name,
    };
  } else if (!dhcpcd_bin.empty()) {
    args = {
        dhcpcd_bin,
        "-4",
        "-B",
        "--noarp",
        "--nogateway",
        "--nohook",
        "resolv.conf,hostname,mtu,ntp,yp",
        "-c",
        hook_path,
        "-f",
        "/dev/null",
        interface_name,
    };
  } else if (!udhcpc_bin.empty()) {
    args = {
        udhcpc_bin, "-i", interface_name, "-f", "-q", "-s", hook_path,
    };
  } else {
    AVE_LOG(LS_ERROR)
        << "No supported DHCP client (dhclient/dhcpcd/udhcpc) found";
    RemoveRuntimeDirLocked();
    return NAME_NOT_FOUND;
  }

  active_ifname_ = interface_name;
  is_go_ = false;
  address_added_ = false;

  child_pid_ = SpawnProcess(args);
  if (child_pid_ <= 0) {
    RemoveRuntimeDirLocked();
    active_ifname_.clear();
    return FAILED_TRANSACTION;
  }

  AVE_LOG(LS_INFO) << "Started GC DHCP client (" << args[0]
                   << " pid=" << child_pid_ << ") on " << interface_name;
  return OK;
}

status_t LinuxIpConfigurator::PollGroupClientAddresses(
    const std::set<std::string>& candidate_go_macs,
    std::string* local_ip,
    std::string* peer_ip) {
  std::scoped_lock lock(mutex_);
  if (is_go_ || active_ifname_.empty()) {
    return NO_INIT;
  }

  unsigned int ifindex = if_nametoindex(active_ifname_.c_str());
  if (ifindex == 0) {
    return DEAD_OBJECT;
  }

  std::string leased_local_ip;
  std::string leased_peer_ip;
  std::string subnet_mask;
  int prefix_len = 0;

  std::ifstream ifs(runtime_dir_ + "/client_lease.info");
  if (ifs.is_open()) {
    std::string line;
    while (std::getline(ifs, line)) {
      size_t eq = line.find('=');
      if (eq == std::string::npos) {
        continue;
      }
      std::string k = line.substr(0, eq);
      std::string v = line.substr(eq + 1);
      if (k == "local_ip") {
        leased_local_ip = v;
      } else if (k == "peer_ip") {
        leased_peer_ip = v;
      } else if (k == "subnet_mask") {
        subnet_mask = v;
      } else if (k == "prefix_len" && !v.empty()) {
        prefix_len = std::atoi(v.c_str());
      }
    }
  }

  if (IsValidIpv4(leased_local_ip) && !address_added_) {
    if (prefix_len <= 0 || prefix_len > 32) {
      prefix_len = subnet_mask.empty() ? 24 : NetmaskToPrefixLen(subnet_mask);
    }
    status_t st = NetlinkModifyIpv4Address(
        static_cast<int>(ifindex), leased_local_ip, prefix_len, /*add=*/true);
    if (st == OK) {
      configured_local_ip_ = leased_local_ip;
      configured_prefix_len_ = prefix_len;
      address_added_ = true;
    }
  }

  std::string iface_ip;
  if (!NetlinkQueryIpv4Address(static_cast<int>(ifindex), &iface_ip)) {
    if (!IsChildAliveLocked()) {
      return DEAD_OBJECT;
    }
    return E_AGAIN;
  }

  if (!IsValidIpv4(leased_peer_ip) || leased_peer_ip == iface_ip) {
    std::set<std::string> norm_macs;
    for (const auto& m : candidate_go_macs) {
      std::string norm;
      if (NormalizeMacAddress(m, &norm)) {
        norm_macs.insert(norm);
      }
    }
    NetlinkQueryNeighborIp(static_cast<int>(ifindex), norm_macs, iface_ip,
                           /*allow_any_single=*/true, &leased_peer_ip);
  }

  if (!IsValidIpv4(leased_peer_ip) || leased_peer_ip == iface_ip) {
    if (!IsChildAliveLocked()) {
      return DEAD_OBJECT;
    }
    return E_AGAIN;
  }

  if (local_ip) {
    *local_ip = iface_ip;
  }
  if (peer_ip) {
    *peer_ip = leased_peer_ip;
  }
  return OK;
}

void LinuxIpConfigurator::Cleanup() {
  std::scoped_lock lock(mutex_);
  StopChildProcessLocked();

  if (address_added_ && !active_ifname_.empty() &&
      !configured_local_ip_.empty()) {
    unsigned int ifindex = if_nametoindex(active_ifname_.c_str());
    if (ifindex != 0) {
      NetlinkModifyIpv4Address(static_cast<int>(ifindex), configured_local_ip_,
                               configured_prefix_len_, /*add=*/false);
    }
  }

  RemoveRuntimeDirLocked();
  active_ifname_.clear();
  configured_local_ip_.clear();
  configured_prefix_len_ = 0;
  address_added_ = false;
  is_go_ = false;
}

std::unique_ptr<IpConfigurator> CreateDefaultIpConfigurator() {
  return std::make_unique<LinuxIpConfigurator>();
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
