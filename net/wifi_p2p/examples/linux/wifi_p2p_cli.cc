/*
 * wifi_p2p_cli.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "base/errors.h"
#include "base/net/wifi_p2p/wifi_p2p_manager.h"

namespace {

using ave::OK;
using ave::status_t;
using ave::StatusToString;
using ave::base::net::wifi_p2p::WifiP2pConfig;
using ave::base::net::wifi_p2p::WifiP2pConnectConfig;
using ave::base::net::wifi_p2p::WifiP2pConnection;
using ave::base::net::wifi_p2p::WifiP2pConnectionRequest;
using ave::base::net::wifi_p2p::WifiP2pGroup;
using ave::base::net::wifi_p2p::WifiP2pGroupRoleToString;
using ave::base::net::wifi_p2p::WifiP2pLocalDevice;
using ave::base::net::wifi_p2p::WifiP2pManager;
using ave::base::net::wifi_p2p::WifiP2pObserver;
using ave::base::net::wifi_p2p::WifiP2pPeer;
using ave::base::net::wifi_p2p::WifiP2pStateToString;
using ave::base::net::wifi_p2p::WifiP2pWpsMethod;
using ave::base::net::wifi_p2p::WifiP2pWpsMethodToString;

std::array<int, 2> g_sig_pipe = {-1, -1};

void SignalHandler(int /*signum*/) {
  if (g_sig_pipe[1] >= 0) {
    const char byte = 1;
    ssize_t unused = write(g_sig_pipe[1], &byte, 1);
    (void)unused;
  }
}

std::string BytesToHexString(const std::vector<uint8_t>& data) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string out;
  out.reserve(data.size() * 2);
  for (uint8_t b : data) {
    out.push_back(kHex[(b >> 4) & 0x0f]);
    out.push_back(kHex[b & 0x0f]);
  }
  return out;
}

bool ParseHexString(const std::string& hex_in, std::vector<uint8_t>* out) {
  std::string s = hex_in;
  if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    s = s.substr(2);
  }
  if (s.empty() || (s.size() % 2) != 0) {
    return false;
  }
  std::vector<uint8_t> bytes;
  bytes.reserve(s.size() / 2);
  for (size_t i = 0; i < s.size(); i += 2) {
    auto hex_val = [](char c) -> int {
      if (c >= '0' && c <= '9') {
        return c - '0';
      }
      if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
      }
      if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
      }
      return -1;
    };
    int hi = hex_val(s[i]);
    int lo = hex_val(s[i + 1]);
    if (hi < 0 || lo < 0) {
      return false;
    }
    bytes.push_back(static_cast<uint8_t>((hi << 4) | lo));
  }
  *out = std::move(bytes);
  return true;
}

// Simple standalone TCP Echo helper for verifying IP reachability after
// OnConnectionReady() without polluting WifiP2pManager's public API.
class TcpEchoHelper {
 public:
  ~TcpEchoHelper() { StopServer(); }

  bool StartServer(const std::string& bind_ip, uint16_t port) {
    StopServer();
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
      return false;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (bind_ip.empty() || bind_ip == "0.0.0.0") {
      addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, bind_ip.c_str(), &addr.sin_addr) != 1) {
      close(fd);
      return false;
    }

    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0 ||
        listen(fd, 4) < 0) {
      close(fd);
      return false;
    }

    listen_fd_ = fd;
    running_.store(true);
    server_thread_ = std::thread([this]() { ServerLoop(); });
    return true;
  }

  void StopServer() {
    running_.store(false);
    if (listen_fd_ >= 0) {
      shutdown(listen_fd_, SHUT_RDWR);
      close(listen_fd_);
      listen_fd_ = -1;
    }
    if (server_thread_.joinable()) {
      server_thread_.join();
    }
  }

  static bool SendEcho(const std::string& ip,
                       uint16_t port,
                       const std::string& payload,
                       std::string* reply_out) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
      return false;
    }
    struct timeval tv{};
    tv.tv_sec = 3;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
      close(fd);
      return false;
    }
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) <
        0) {
      close(fd);
      return false;
    }
    std::string msg = payload + "\n";
    if (send(fd, msg.data(), msg.size(), 0) < 0) {
      close(fd);
      return false;
    }
    std::array<char, 1024> buf{};
    ssize_t n = recv(fd, buf.data(), buf.size() - 1, 0);
    close(fd);
    if (n <= 0) {
      return false;
    }
    std::string reply(buf.data(), static_cast<size_t>(n));
    while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) {
      reply.pop_back();
    }
    if (reply_out) {
      *reply_out = std::move(reply);
    }
    return true;
  }

 private:
  void ServerLoop() {
    while (running_.load()) {
      struct pollfd pfd{};
      pfd.fd = listen_fd_;
      pfd.events = POLLIN;
      int pr = poll(&pfd, 1, 250);
      if (pr <= 0 || !running_.load()) {
        continue;
      }
      struct sockaddr_in peer{};
      socklen_t peer_len = sizeof(peer);
      int client = accept(listen_fd_, reinterpret_cast<struct sockaddr*>(&peer),
                          &peer_len);
      if (client < 0) {
        continue;
      }
      std::array<char, INET_ADDRSTRLEN> peer_ip{};
      inet_ntop(AF_INET, &peer.sin_addr, peer_ip.data(), peer_ip.size());
      std::array<char, 1024> buf{};
      ssize_t n = recv(client, buf.data(), buf.size() - 1, 0);
      if (n > 0) {
        send(client, buf.data(), static_cast<size_t>(n), 0);
        std::string text(buf.data(), static_cast<size_t>(n));
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
          text.pop_back();
        }
        std::cout << "\n[ECHO-SERVER] From " << peer_ip.data() << ": " << text
                  << "\np2p> " << std::flush;
      }
      close(client);
    }
  }

  int listen_fd_ = -1;
  std::atomic<bool> running_{false};
  std::thread server_thread_;
};

class CliObserver final : public WifiP2pObserver {
 public:
  void OnPeersChanged(const std::vector<WifiP2pPeer>& peers) override {
    std::scoped_lock lock(print_mutex_);
    std::cout << "\n[EVENT] Peers updated (" << peers.size() << " total)\n";
    for (const auto& p : peers) {
      std::cout << "  Name: "
                << (p.device_name.empty() ? "<unknown>" : p.device_name)
                << "\n  Address: " << p.device_address;
      if (!p.interface_address.empty()) {
        std::cout << " (iface: " << p.interface_address << ")";
      }
      std::cout << "\n  WFD: "
                << (p.wfd_subelements.empty()
                        ? "none"
                        : BytesToHexString(p.wfd_subelements))
                << "\n";
    }
    std::cout << "p2p> " << std::flush;
  }

  void OnConnectionRequested(const WifiP2pConnectionRequest& request) override {
    std::scoped_lock lock(print_mutex_);
    std::cout << "\n[EVENT] Connection requested\n"
              << "  Peer: " << request.peer_address;
    if (!request.peer_name.empty()) {
      std::cout << " (" << request.peer_name << ")";
    }
    std::cout << "\n  WPS: " << WifiP2pWpsMethodToString(request.wps_method);
    if (!request.pin.empty()) {
      std::cout << "\n  PIN: " << request.pin;
    }
    std::cout << "\n  Hint: run `accept " << request.peer_address << "`\n"
              << "p2p> " << std::flush;
  }

  void OnGroupStarted(const WifiP2pGroup& group) override {
    std::scoped_lock lock(print_mutex_);
    std::cout << "\n[EVENT] Group started\n"
              << "  Interface: " << group.interface_name << "\n"
              << "  Role: " << WifiP2pGroupRoleToString(group.role) << "\n";
    if (!group.ssid.empty()) {
      std::cout << "  SSID: " << group.ssid << "\n";
    }
    if (!group.local_interface_address.empty()) {
      std::cout << "  Group MAC: " << group.local_interface_address << "\n";
    }
    if (!group.group_owner_address.empty()) {
      std::cout << "  GO Address: " << group.group_owner_address << "\n";
    }
    std::cout << "p2p> " << std::flush;
  }

  void OnConnectionReady(const WifiP2pConnection& connection) override {
    std::scoped_lock lock(print_mutex_);
    std::cout << "\n[EVENT] Connection ready\n"
              << "  Interface: " << connection.group.interface_name << "\n"
              << "  Role: " << WifiP2pGroupRoleToString(connection.group.role)
              << "\n"
              << "  Peer Device: " << connection.peer_device_address << "\n"
              << "  Local IP: " << connection.local_ip << "\n"
              << "  Peer IP: " << connection.peer_ip << "\n"
              << "p2p> " << std::flush;
  }

  void OnDisconnected() override {
    std::scoped_lock lock(print_mutex_);
    std::cout << "\n[EVENT] Disconnected\np2p> " << std::flush;
  }

  void OnError(status_t error) override {
    std::scoped_lock lock(print_mutex_);
    std::cout << "\n[EVENT] Error: " << StatusToString(error) << " (" << error
              << ")\np2p> " << std::flush;
  }

 private:
  std::mutex print_mutex_;
};

void PrintHelp() {
  std::cout << "Available commands:\n"
            << "  help                         Show this help message\n"
            << "  status                       Show local device and state\n"
            << "  name <device_name>           Set local P2P device name\n"
            << "  discover                     Start P2P peer discovery\n"
            << "  stop_discover                Stop P2P peer discovery\n"
            << "  listen                       Enter P2P listen state\n"
            << "  stop_listen                  Stop P2P listen state\n"
            << "  peers                        List discovered P2P peers\n"
            << "  connect <peer_mac> [intent]  Connect to peer via PBC\n"
            << "  accept <peer_mac> [pin]      Accept inbound connection\n"
            << "  cancel                       Cancel pending connection\n"
            << "  disconnect                   Remove active P2P group\n"
            << "  wfd_set <hex_subelements>    Set unified WFD subelements\n"
            << "  wfd_clear                    Disable WFD and clear IE\n"
            << "  group                        Show current group/IP details\n"
            << "  echo_server [port]           Start TCP echo server (9999)\n"
            << "  echo_stop                    Stop TCP echo server\n"
            << "  echo_send <ip> <port> <msg>  Send TCP echo test message\n"
            << "  quit                         Shutdown and exit\n";
}

void PrintUsage(const char* prog) {
  std::cout << "Usage: " << prog << " [options]\n"
            << "  --ctrl-path <path>    wpa_supplicant control socket "
               "(default: /run/wpa_supplicant/wlan0)\n"
            << "  --go-ip <ipv4>        Local GO IPv4 address "
               "(default: 192.168.49.1)\n"
            << "  --dhcp-start <ipv4>   GO DHCP pool start "
               "(default: 192.168.49.2)\n"
            << "  --dhcp-end <ipv4>     GO DHCP pool end "
               "(default: 192.168.49.20)\n"
            << "  --help                Show usage\n";
}

}  // namespace

int main(int argc, char* argv[]) {
  WifiP2pConfig config;
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      PrintUsage(argv[0]);
      return 0;
    }
    if (arg == "--ctrl-path" && i + 1 < argc) {
      config.ctrl_path = argv[++i];
    } else if (arg == "--go-ip" && i + 1 < argc) {
      config.go_ip = argv[++i];
    } else if (arg == "--dhcp-start" && i + 1 < argc) {
      config.dhcp_range_start = argv[++i];
    } else if (arg == "--dhcp-end" && i + 1 < argc) {
      config.dhcp_range_end = argv[++i];
    } else {
      std::cerr << "Unknown argument: " << arg << "\n";
      PrintUsage(argv[0]);
      return 1;
    }
  }

  if (pipe(g_sig_pipe.data()) != 0) {
    std::perror("pipe");
    return 1;
  }
  fcntl(g_sig_pipe[0], F_SETFL, O_NONBLOCK);
  fcntl(g_sig_pipe[1], F_SETFL, O_NONBLOCK);

  struct sigaction sa{};
  sa.sa_handler = SignalHandler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  sigaction(SIGINT, &sa, nullptr);
  sigaction(SIGTERM, &sa, nullptr);

  auto manager = WifiP2pManager::Create(config);
  if (!manager) {
    std::cerr << "Failed to create WifiP2pManager for current platform\n";
    return 1;
  }

  CliObserver observer;
  manager->SetObserver(&observer);

  status_t st = manager->Initialize();
  if (st != OK) {
    std::cerr << "Initialize failed on " << config.ctrl_path << ": "
              << StatusToString(st) << " (" << st << ")\n";
    manager->SetObserver(nullptr);
    close(g_sig_pipe[0]);
    close(g_sig_pipe[1]);
    return 1;
  }

  TcpEchoHelper echo_helper;
  std::cout << "P2P CLI initialized (" << config.ctrl_path
            << "). Type 'help' for commands.\n";
  std::cout << "p2p> " << std::flush;

  std::string line_buf;
  bool running = true;
  while (running) {
    std::array<struct pollfd, 2> pfds{};
    pfds[0].fd = STDIN_FILENO;
    pfds[0].events = POLLIN;
    pfds[1].fd = g_sig_pipe[0];
    pfds[1].events = POLLIN;

    int pr = poll(pfds.data(), pfds.size(), -1);
    if (pr < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if ((pfds[1].revents & POLLIN) != 0) {
      std::cout << "\nInterrupted, shutting down...\n";
      break;
    }
    if ((pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
      continue;
    }

    char ch = '\0';
    ssize_t n = read(STDIN_FILENO, &ch, 1);
    if (n <= 0) {
      std::cout << "\n";
      break;
    }
    if (ch != '\n') {
      if (ch != '\r') {
        line_buf.push_back(ch);
      }
      continue;
    }

    std::string line = std::move(line_buf);
    line_buf.clear();

    std::istringstream iss(line);
    std::string cmd;
    if (!(iss >> cmd)) {
      std::cout << "p2p> " << std::flush;
      continue;
    }

    if (cmd == "help") {
      PrintHelp();
    } else if (cmd == "status") {
      WifiP2pLocalDevice local = manager->GetLocalDevice();
      std::cout << "State: " << WifiP2pStateToString(manager->GetState())
                << "\n"
                << "Discovering: " << (manager->IsDiscovering() ? "yes" : "no")
                << "\n"
                << "Listening: " << (manager->IsListening() ? "yes" : "no")
                << "\n"
                << "Device Address: "
                << (local.device_address.empty() ? "<unknown>"
                                                 : local.device_address)
                << "\n"
                << "Device Name: "
                << (local.device_name.empty() ? "<default>" : local.device_name)
                << "\n"
                << "WFD Subelements: "
                << (local.wfd_subelements.empty()
                        ? "disabled"
                        : BytesToHexString(local.wfd_subelements))
                << "\n";
    } else if (cmd == "name") {
      std::string dev_name;
      std::getline(iss >> std::ws, dev_name);
      status_t res = manager->SetDeviceName(dev_name);
      std::cout << "SetDeviceName: " << StatusToString(res) << "\n";
    } else if (cmd == "discover") {
      status_t res = manager->StartDiscovery();
      std::cout << "StartDiscovery: " << StatusToString(res) << "\n";
    } else if (cmd == "stop_discover") {
      status_t res = manager->StopDiscovery();
      std::cout << "StopDiscovery: " << StatusToString(res) << "\n";
    } else if (cmd == "listen") {
      status_t res = manager->StartListen();
      std::cout << "StartListen: " << StatusToString(res) << "\n";
    } else if (cmd == "stop_listen") {
      status_t res = manager->StopListen();
      std::cout << "StopListen: " << StatusToString(res) << "\n";
    } else if (cmd == "peers") {
      auto peers = manager->GetPeers();
      std::cout << "Peers (" << peers.size() << "):\n";
      for (const auto& p : peers) {
        std::cout << "  " << p.device_address << "  name='" << p.device_name
                  << "'  wfd="
                  << (p.wfd_subelements.empty()
                          ? "none"
                          : BytesToHexString(p.wfd_subelements))
                  << "\n";
      }
    } else if (cmd == "connect") {
      WifiP2pConnectConfig cfg;
      if (!(iss >> cfg.peer_address)) {
        std::cout << "Usage: connect <peer_mac> [go_intent]\n";
      } else {
        int intent = -1;
        if (iss >> intent) {
          cfg.group_owner_intent = intent;
        }
        cfg.wps_method = WifiP2pWpsMethod::kPbc;
        status_t res = manager->Connect(cfg);
        std::cout << "Connect: " << StatusToString(res) << "\n";
      }
    } else if (cmd == "accept") {
      std::string mac;
      std::string pin;
      if (!(iss >> mac)) {
        std::cout << "Usage: accept <peer_mac> [pin]\n";
      } else {
        iss >> pin;
        status_t res = manager->AcceptConnection(mac, pin);
        std::cout << "AcceptConnection: " << StatusToString(res) << "\n";
      }
    } else if (cmd == "cancel") {
      status_t res = manager->CancelConnect();
      std::cout << "CancelConnect: " << StatusToString(res) << "\n";
    } else if (cmd == "disconnect") {
      status_t res = manager->Disconnect();
      std::cout << "Disconnect: " << StatusToString(res) << "\n";
    } else if (cmd == "wfd_set") {
      std::string hex;
      if (!(iss >> hex)) {
        std::cout << "Usage: wfd_set <hex_subelements>\n";
      } else {
        std::vector<uint8_t> bytes;
        if (!ParseHexString(hex, &bytes)) {
          std::cout << "Invalid hex string\n";
        } else {
          status_t res = manager->SetWfdSubelements(bytes);
          std::cout << "SetWfdSubelements: " << StatusToString(res) << "\n";
        }
      }
    } else if (cmd == "wfd_clear") {
      status_t res = manager->SetWfdSubelements({});
      std::cout << "ClearWfdSubelements: " << StatusToString(res) << "\n";
    } else if (cmd == "group") {
      auto grp = manager->GetCurrentGroup();
      auto conn = manager->GetCurrentConnection();
      if (!grp) {
        std::cout << "No active P2P group\n";
      } else {
        std::cout << "Interface: " << grp->interface_name << "\n"
                  << "Role: " << WifiP2pGroupRoleToString(grp->role) << "\n"
                  << "SSID: " << grp->ssid << "\n"
                  << "Frequency: " << grp->frequency_mhz << " MHz\n"
                  << "Group MAC: " << grp->local_interface_address << "\n"
                  << "GO Address: " << grp->group_owner_address << "\n";
        if (conn) {
          std::cout << "Peer Device: " << conn->peer_device_address << "\n"
                    << "Local IP: " << conn->local_ip << "\n"
                    << "Peer IP: " << conn->peer_ip << "\n";
        } else {
          std::cout << "IP Status: pending\n";
        }
      }
    } else if (cmd == "echo_server") {
      uint16_t port = 9999;
      iss >> port;
      std::string bind_ip = "0.0.0.0";
      if (auto conn = manager->GetCurrentConnection()) {
        bind_ip = conn->local_ip;
      }
      if (echo_helper.StartServer(bind_ip, port)) {
        std::cout << "TCP Echo server listening on " << bind_ip << ":" << port
                  << "\n";
      } else {
        std::cout << "Failed to start TCP Echo server\n";
      }
    } else if (cmd == "echo_stop") {
      echo_helper.StopServer();
      std::cout << "TCP Echo server stopped\n";
    } else if (cmd == "echo_send") {
      std::string ip;
      uint16_t port = 0;
      std::string msg;
      if (!(iss >> ip >> port) || !std::getline(iss >> std::ws, msg)) {
        std::cout << "Usage: echo_send <ip> <port> <message>\n";
      } else {
        std::string reply;
        if (TcpEchoHelper::SendEcho(ip, port, msg, &reply)) {
          std::cout << "Echo reply: " << reply << "\n";
        } else {
          std::cout << "Echo send/recv failed\n";
        }
      }
    } else if (cmd == "quit" || cmd == "exit") {
      running = false;
      continue;
    } else {
      std::cout << "Unknown command: " << cmd << ". Type 'help'.\n";
    }

    std::cout << "p2p> " << std::flush;
  }

  echo_helper.StopServer();
  manager->SetObserver(nullptr);
  manager->Shutdown();
  close(g_sig_pipe[0]);
  close(g_sig_pipe[1]);
  return 0;
}
