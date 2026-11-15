/*
 * p2p_types.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_P2P_P2P_TYPES_H_
#define BASE_NET_P2P_P2P_TYPES_H_

#include <cstdint>
#include <string>
#include <vector>

namespace ave {
namespace base {
class TaskRunner;

namespace net {
class SocketThread;

namespace p2p {

enum class P2PState {
  kUninitialized = 0,
  kIdle,
  kConnecting,
  kGroupFormed,
  kConnected,
  kDisconnecting,
};

enum class P2PGroupRole {
  kOwner = 0,
  kClient,
};

enum class P2PWpsMethod {
  kPbc = 0,
  kDisplay,
  kKeypad,
};

struct P2PLocalDevice {
  // P2P Device MAC address (distinct from P2P Group Interface MAC).
  std::string device_address;
  std::string device_name;
  // Unified WFD Subelements sequence: [subelem_id (1B)][be16_len
  // (2B)][payload].
  std::vector<uint8_t> wfd_subelements;
};

struct P2PPeer {
  // Peer's P2P Device MAC address.
  std::string device_address;
  // Peer's P2P Group/Interface MAC address when known (may differ from
  // device_address).
  std::string interface_address;
  std::string device_name;
  uint16_t config_methods = 0;
  uint8_t device_capability = 0;
  uint8_t group_capability = 0;
  // Unified WFD Subelements sequence: [subelem_id (1B)][be16_len
  // (2B)][payload].
  std::vector<uint8_t> wfd_subelements;
};

struct P2PConnectConfig {
  // Target peer's P2P Device MAC address.
  std::string peer_address;
  P2PWpsMethod wps_method = P2PWpsMethod::kPbc;
  // -1 uses platform default; 0..15 specifies explicit GO negotiation intent.
  int group_owner_intent = -1;
  std::string pin;
  // Join an already running autonomous Group Owner directly when true.
  bool join_existing_group = false;
};

struct P2PConnectionRequest {
  // Requesting peer's P2P Device MAC address.
  std::string peer_address;
  std::string peer_name;
  P2PWpsMethod wps_method = P2PWpsMethod::kPbc;
  // Populated when wps_method == kDisplay and a PIN was generated to display,
  // or when supplied by upper layer.
  std::string pin;
  int group_owner_intent = -1;
};

struct P2PGroup {
  // Group network interface name (e.g. "p2p-wlan1-0" or "p2p0").
  std::string interface_name;
  P2PGroupRole role = P2PGroupRole::kClient;
  std::string ssid;
  int frequency_mhz = 0;
  // Local P2P Group Interface MAC address (distinct from local P2P Device MAC).
  std::string local_interface_address;
  // Group Owner's P2P Device MAC address (or GO address reported by platform).
  std::string group_owner_address;
};

struct P2PConnection {
  P2PGroup group;
  // Connected peer's P2P Device MAC address.
  std::string peer_device_address;
  // Connected peer's Group Interface MAC address when known.
  std::string peer_interface_address;
  // Determined IPv4 addresses ready for TCP/UDP socket communication.
  std::string local_ip;
  std::string peer_ip;
};

struct P2PConfig {
  // Linux: path to primary wpa_supplicant control socket, e.g.
  // "/run/wpa_supplicant/wlan1". Ignored on Android.
  std::string ctrl_path = "/run/wpa_supplicant/wlan0";

  // Linux: directory where dynamically created group interface control sockets
  // (e.g. "p2p-wlan0-0") reside. Defaults to parent directory of ctrl_path.
  std::string ctrl_dir;

  // Linux GO IPv4 configuration (only applied to the P2P group interface).
  std::string go_ip = "192.168.49.1";
  int go_prefix_len = 24;
  std::string dhcp_range_start = "192.168.49.2";
  std::string dhcp_range_end = "192.168.49.20";

  // Timeouts for asynchronous P2P negotiation and IP assignment.
  int connect_timeout_ms = 30000;
  int ip_config_timeout_ms = 15000;

  // Optional external C++ event loop thread (ave::base::net::SocketThread).
  // When null, P2PManager creates and owns an internal SocketThread.
  SocketThread* event_thread = nullptr;

  // Optional external TaskRunner for P2PObserver delivery. When null, observer
  // callbacks are delivered on event_thread.
  TaskRunner* callback_runner = nullptr;
};

const char* P2PStateToString(P2PState state);
const char* P2PGroupRoleToString(P2PGroupRole role);
const char* P2PWpsMethodToString(P2PWpsMethod method);

// Validates and normalizes a colon-separated 6-octet MAC address to lowercase
// "aa:bb:cc:dd:ee:ff". Returns false if malformed.
bool NormalizeMacAddress(const std::string& input, std::string* normalized);

}  // namespace p2p
}  // namespace net

using net::p2p::P2PConfig;
using net::p2p::P2PConnectConfig;
using net::p2p::P2PConnection;
using net::p2p::P2PConnectionRequest;
using net::p2p::P2PGroup;
using net::p2p::P2PGroupRole;
using net::p2p::P2PLocalDevice;
using net::p2p::P2PPeer;
using net::p2p::P2PState;
using net::p2p::P2PWpsMethod;

}  // namespace base
}  // namespace ave

#endif  // BASE_NET_P2P_P2P_TYPES_H_
