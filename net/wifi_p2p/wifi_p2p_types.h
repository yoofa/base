/*
 * wifi_p2p_types.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_WIFI_P2P_TYPES_H_
#define BASE_NET_WIFI_P2P_WIFI_P2P_TYPES_H_

#include <cstdint>
#include <string>
#include <vector>

namespace ave {
namespace base {
class TaskRunner;

namespace net {
class SocketThread;

namespace wifi_p2p {

enum class WifiP2pState {
  kUninitialized = 0,
  kIdle,
  kConnecting,
  kGroupFormed,
  kConnected,
  kDisconnecting,
};

enum class WifiP2pGroupRole {
  kOwner = 0,
  kClient,
};

enum class WifiP2pWpsMethod {
  kPbc = 0,
  kDisplay,
  kKeypad,
};

struct WifiP2pLocalDevice {
  // P2P Device MAC address (distinct from P2P Group Interface MAC).
  std::string device_address;
  std::string device_name;
  // Unified WFD Subelements sequence: [subelem_id (1B)][be16_len
  // (2B)][payload].
  std::vector<uint8_t> wfd_subelements;
};

struct WifiP2pPeer {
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

struct WifiP2pConnectConfig {
  // Target peer's P2P Device MAC address.
  std::string peer_address;
  WifiP2pWpsMethod wps_method = WifiP2pWpsMethod::kPbc;
  // -1 uses platform default; 0..15 specifies explicit GO negotiation intent.
  int group_owner_intent = -1;
  std::string pin;
  // Join an already running autonomous Group Owner directly when true.
  bool join_existing_group = false;
};

struct WifiP2pConnectionRequest {
  // Requesting peer's P2P Device MAC address.
  std::string peer_address;
  std::string peer_name;
  WifiP2pWpsMethod wps_method = WifiP2pWpsMethod::kPbc;
  // Populated when wps_method == kDisplay and a PIN was generated to display,
  // or when supplied by upper layer.
  std::string pin;
  int group_owner_intent = -1;
};

struct WifiP2pGroup {
  // Group network interface name (e.g. "p2p-wlan1-0" or "p2p0").
  std::string interface_name;
  WifiP2pGroupRole role = WifiP2pGroupRole::kClient;
  std::string ssid;
  int frequency_mhz = 0;
  // Local P2P Group Interface MAC address (distinct from local P2P Device MAC).
  std::string local_interface_address;
  // Group Owner's P2P Device MAC address (or GO address reported by platform).
  std::string group_owner_address;
};

struct WifiP2pConnection {
  WifiP2pGroup group;
  // Connected peer's P2P Device MAC address.
  std::string peer_device_address;
  // Connected peer's Group Interface MAC address when known.
  std::string peer_interface_address;
  // Determined IPv4 addresses ready for TCP/UDP socket communication.
  std::string local_ip;
  std::string peer_ip;
};

struct WifiP2pConfig {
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
  // When null, WifiP2pManager creates and owns an internal SocketThread.
  SocketThread* event_thread = nullptr;

  // Optional external TaskRunner for WifiP2pObserver delivery. When null,
  // observer callbacks are delivered on event_thread.
  TaskRunner* callback_runner = nullptr;
};

const char* WifiP2pStateToString(WifiP2pState state);
const char* WifiP2pGroupRoleToString(WifiP2pGroupRole role);
const char* WifiP2pWpsMethodToString(WifiP2pWpsMethod method);

// Validates and normalizes a colon-separated 6-octet MAC address to lowercase
// "aa:bb:cc:dd:ee:ff". Returns false if malformed.
bool NormalizeMacAddress(const std::string& input, std::string* normalized);

}  // namespace wifi_p2p
}  // namespace net

using net::wifi_p2p::WifiP2pConfig;
using net::wifi_p2p::WifiP2pConnectConfig;
using net::wifi_p2p::WifiP2pConnection;
using net::wifi_p2p::WifiP2pConnectionRequest;
using net::wifi_p2p::WifiP2pGroup;
using net::wifi_p2p::WifiP2pGroupRole;
using net::wifi_p2p::WifiP2pLocalDevice;
using net::wifi_p2p::WifiP2pPeer;
using net::wifi_p2p::WifiP2pState;
using net::wifi_p2p::WifiP2pWpsMethod;

}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_WIFI_P2P_TYPES_H_
