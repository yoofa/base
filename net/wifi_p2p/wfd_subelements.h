/*
 * wfd_subelements.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_WFD_SUBELEMENTS_H_
#define BASE_NET_WIFI_P2P_WFD_SUBELEMENTS_H_

#include <cstdint>
#include <string>
#include <vector>

#include "base/errors.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

constexpr uint8_t kWfdSubelemDeviceInfo = 0;
constexpr uint8_t kWfdSubelemR2DeviceInfo = 9;
constexpr uint8_t kMaxWfdSubelemId = 10;

struct WfdSubelementEntry {
  uint8_t id = 0;
  std::vector<uint8_t> payload;
};

// Representation of WFD fields configurable through Android's public
// WifiP2pWfdInfo API. Any subelements or bits not lossless-representable here
// are rejected with NOT_SUPPORTED rather than silently dropped.
struct AndroidWfdParams {
  bool enabled = false;
  int device_type = 0;
  bool session_available = false;
  bool coupled_sink_at_source = false;
  bool coupled_sink_at_sink = false;
  bool content_protection = false;
  int control_port = 0;
  int max_throughput = 0;
  bool has_r2 = false;
  int r2_device_type = 0;
};

// Parses and validates a unified WFD subelements byte buffer:
//   repeated [subelem_id (1B)][be16_length (2B)][payload (length B)]
// Empty input is valid and yields an empty list (WFD disabled).
// Malformed or truncated framing returns BAD_VALUE.
status_t ParseWfdSubelements(const std::vector<uint8_t>& raw,
                             std::vector<WfdSubelementEntry>* entries);

// Serializes WfdSubelementEntry items back into the unified byte format.
std::vector<uint8_t> SerializeWfdSubelements(
    const std::vector<WfdSubelementEntry>& entries);

// Formats a single WfdSubelementEntry's [be16_length][payload] as lowercase hex
// for wpa_supplicant `WFD_SUBELEM_SET <id> <hex>`.
std::string FormatWpaSubelementValueHex(const WfdSubelementEntry& entry);

// Reconstructs unified WFD subelements from wpa_supplicant's
// `wfd_dev_info=0x..` (6-byte payload of subelem 0) and optional
// `wfd_r2_dev_info=0x..` (2-byte payload of subelem 9) reported in
// P2P-DEVICE-FOUND events.
std::vector<uint8_t> BuildWfdSubelementsFromWpaEventHex(
    const std::string& wfd_dev_info_hex,
    const std::string& wfd_r2_dev_info_hex = "");

// Converts unified WFD subelements to AndroidWfdParams.
// Returns BAD_VALUE on framing errors, or NOT_SUPPORTED if the input contains
// subelements or flags that Android's WifiP2pWfdInfo cannot represent without
// losing data.
status_t ConvertWfdSubelementsToAndroid(const std::vector<uint8_t>& raw,
                                        AndroidWfdParams* out);

// Reconstructs unified WFD subelements from Android peer WifiP2pWfdInfo values.
std::vector<uint8_t> BuildWfdSubelementsFromAndroid(uint16_t device_info,
                                                    uint16_t control_port,
                                                    uint16_t max_throughput,
                                                    bool has_r2,
                                                    uint16_t r2_device_info);

bool HexToBytes(const std::string& hex, std::vector<uint8_t>* out);
std::string BytesToHex(const std::vector<uint8_t>& bytes);

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_WFD_SUBELEMENTS_H_
