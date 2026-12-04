/*
 * wpa_event_parser.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_LINUX_WPA_EVENT_PARSER_H_
#define BASE_NET_WIFI_P2P_LINUX_WPA_EVENT_PARSER_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/net/wifi_p2p/wifi_p2p_types.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

enum class WpaEventType {
  kUnknown = 0,
  kDeviceFound,
  kDeviceLost,
  kFindStopped,
  kProvDiscPbcReq,
  kProvDiscShowPin,
  kProvDiscEnterPin,
  kProvDiscFailure,
  kGoNegRequest,
  kGoNegSuccess,
  kGoNegFailure,
  kGroupFormationSuccess,
  kGroupFormationFailure,
  kGroupStarted,
  kGroupRemoved,
  kApStaConnected,
  kApStaDisconnected,
  kTerminating,
};

struct WpaParsedEvent {
  WpaEventType type = WpaEventType::kUnknown;
  // Populated when the message carried an `IFNAME=<iface>` prefix.
  std::string source_interface;
  int severity = -1;

  // Device discovery / peer fields
  WifiP2pPeer peer;

  // Provision discovery & GO negotiation fields
  std::string peer_address;
  std::string peer_interface_address;
  std::string peer_name;
  WifiP2pWpsMethod wps_method = WifiP2pWpsMethod::kPbc;
  std::string pin;
  int go_intent = -1;
  int status_code = 0;

  // Group lifecycle fields
  std::string group_interface;
  WifiP2pGroupRole role = WifiP2pGroupRole::kClient;
  std::string ssid;
  int frequency_mhz = 0;
  std::string go_device_address;
  std::string removal_reason;

  // AP-STA-CONNECTED / DISCONNECTED fields
  std::string sta_interface_address;
  std::string sta_p2p_device_address;
  std::string sta_ip_address;
};

struct WpaStatusInfo {
  std::string address;
  std::string p2p_device_address;
  std::string wpa_state;
  std::string ip_address;
};

struct WpaPeerDetail {
  std::string device_address;
  std::string device_name;
  std::string intended_address;
  uint16_t config_methods = 0;
  uint8_t dev_capab = 0;
  uint8_t group_capab = 0;
  std::vector<uint8_t> wfd_subelements;
};

// Parses a raw unsolicited control message from wpa_supplicant.
WpaParsedEvent ParseWpaEvent(const std::string& raw_message);

// Parses key=value lines returned by wpa_supplicant `STATUS`.
WpaStatusInfo ParseWpaStatusResponse(const std::string& response);

// Parses key=value lines returned by wpa_supplicant `P2P_PEER <addr>`.
bool ParseWpaPeerResponse(const std::string& response, WpaPeerDetail* out);

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_LINUX_WPA_EVENT_PARSER_H_
