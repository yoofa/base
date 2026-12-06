/*
 * wfd_subelements.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/wfd_subelements.h"

#include <cctype>
#include <cstdio>
#include <set>
#include <string_view>

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

namespace {

constexpr uint16_t kDeviceTypeMask = 0x0003;
constexpr uint16_t kCoupledSinkAtSourceBit = 0x0004;
constexpr uint16_t kCoupledSinkAtSinkBit = 0x0008;
constexpr uint16_t kSessionAvailabilityMask = 0x0030;
constexpr uint16_t kSessionAvailableValue = 0x0010;
constexpr uint16_t kContentProtectionBit = 0x0100;

constexpr uint16_t kAndroidSupportedDeviceInfoMask =
    kDeviceTypeMask | kCoupledSinkAtSourceBit | kCoupledSinkAtSinkBit |
    kSessionAvailabilityMask | kContentProtectionBit;

constexpr uint16_t kR2DeviceTypeMask = 0x0003;

int HexNibble(char c) {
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
}

std::string StripHexPrefix(const std::string& hex) {
  if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
    return hex.substr(2);
  }
  return hex;
}

}  // namespace

bool HexToBytes(const std::string& hex_input, std::vector<uint8_t>* out) {
  if (!out) {
    return false;
  }
  std::string hex = StripHexPrefix(hex_input);
  if (hex.size() % 2 != 0) {
    return false;
  }
  std::vector<uint8_t> result;
  result.reserve(hex.size() / 2);
  for (size_t i = 0; i < hex.size(); i += 2) {
    int hi = HexNibble(hex[i]);
    int lo = HexNibble(hex[i + 1]);
    if (hi < 0 || lo < 0) {
      return false;
    }
    result.push_back(static_cast<uint8_t>((hi << 4) | lo));
  }
  *out = std::move(result);
  return true;
}

std::string BytesToHex(const std::vector<uint8_t>& bytes) {
  static constexpr std::string_view kHexChars = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (uint8_t b : bytes) {
    out.push_back(kHexChars[(b >> 4) & 0x0f]);
    out.push_back(kHexChars[b & 0x0f]);
  }
  return out;
}

status_t ParseWfdSubelements(const std::vector<uint8_t>& raw,
                             std::vector<WfdSubelementEntry>* entries) {
  if (!entries) {
    return BAD_VALUE;
  }
  entries->clear();
  if (raw.empty()) {
    return OK;
  }

  std::set<uint8_t> seen_ids;
  size_t offset = 0;
  while (offset < raw.size()) {
    if (raw.size() - offset < 3) {
      entries->clear();
      return BAD_VALUE;
    }
    uint8_t id = raw[offset];
    uint16_t length = (static_cast<uint16_t>(raw[offset + 1]) << 8) |
                      static_cast<uint16_t>(raw[offset + 2]);
    offset += 3;

    if (length == 0 || raw.size() - offset < length) {
      entries->clear();
      return BAD_VALUE;
    }
    if (id == kWfdSubelemDeviceInfo && length != 6) {
      entries->clear();
      return BAD_VALUE;
    }
    if (id == kWfdSubelemR2DeviceInfo && length != 2) {
      entries->clear();
      return BAD_VALUE;
    }
    if (!seen_ids.insert(id).second) {
      // Duplicate subelement IDs in a single WFD IE block are invalid.
      entries->clear();
      return BAD_VALUE;
    }

    WfdSubelementEntry entry;
    entry.id = id;
    entry.payload.assign(raw.begin() + static_cast<ptrdiff_t>(offset),
                         raw.begin() + static_cast<ptrdiff_t>(offset + length));
    entries->push_back(std::move(entry));
    offset += length;
  }
  return OK;
}

std::vector<uint8_t> SerializeWfdSubelements(
    const std::vector<WfdSubelementEntry>& entries) {
  std::vector<uint8_t> out;
  for (const auto& entry : entries) {
    auto len = static_cast<uint16_t>(entry.payload.size());
    out.push_back(entry.id);
    out.push_back(static_cast<uint8_t>((len >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>(len & 0xff));
    out.insert(out.end(), entry.payload.begin(), entry.payload.end());
  }
  return out;
}

std::string FormatWpaSubelementValueHex(const WfdSubelementEntry& entry) {
  std::vector<uint8_t> buf;
  buf.reserve(2 + entry.payload.size());
  auto len = static_cast<uint16_t>(entry.payload.size());
  buf.push_back(static_cast<uint8_t>((len >> 8) & 0xff));
  buf.push_back(static_cast<uint8_t>(len & 0xff));
  buf.insert(buf.end(), entry.payload.begin(), entry.payload.end());
  return BytesToHex(buf);
}

std::vector<uint8_t> BuildWfdSubelementsFromWpaEventHex(
    const std::string& wfd_dev_info_hex,
    const std::string& wfd_r2_dev_info_hex) {
  std::vector<WfdSubelementEntry> entries;
  if (!wfd_dev_info_hex.empty()) {
    std::vector<uint8_t> dev_info;
    if (HexToBytes(wfd_dev_info_hex, &dev_info) && !dev_info.empty()) {
      entries.push_back(
          {.id = kWfdSubelemDeviceInfo, .payload = std::move(dev_info)});
    }
  }
  if (!wfd_r2_dev_info_hex.empty()) {
    std::vector<uint8_t> r2_info;
    if (HexToBytes(wfd_r2_dev_info_hex, &r2_info) && !r2_info.empty()) {
      entries.push_back(
          {.id = kWfdSubelemR2DeviceInfo, .payload = std::move(r2_info)});
    }
  }
  return SerializeWfdSubelements(entries);
}

status_t ConvertWfdSubelementsToAndroid(const std::vector<uint8_t>& raw,
                                        AndroidWfdParams* out) {
  if (!out) {
    return BAD_VALUE;
  }
  *out = AndroidWfdParams{};
  if (raw.empty()) {
    out->enabled = false;
    return OK;
  }

  std::vector<WfdSubelementEntry> entries;
  status_t status = ParseWfdSubelements(raw, &entries);
  if (status != OK) {
    return status;
  }

  bool has_dev_info = false;
  for (const auto& entry : entries) {
    if (entry.id == kWfdSubelemDeviceInfo) {
      has_dev_info = true;
      uint16_t dev_info = (static_cast<uint16_t>(entry.payload[0]) << 8) |
                          static_cast<uint16_t>(entry.payload[1]);
      uint16_t ctrl_port = (static_cast<uint16_t>(entry.payload[2]) << 8) |
                           static_cast<uint16_t>(entry.payload[3]);
      uint16_t max_tp = (static_cast<uint16_t>(entry.payload[4]) << 8) |
                        static_cast<uint16_t>(entry.payload[5]);

      // Reject any flags outside WifiP2pWfdInfo's public setter surface so we
      // never silently drop caller-requested bits.
      if ((dev_info & ~kAndroidSupportedDeviceInfoMask) != 0) {
        return NOT_SUPPORTED;
      }
      uint16_t session_bits = dev_info & kSessionAvailabilityMask;
      if (session_bits != 0 && session_bits != kSessionAvailableValue) {
        return NOT_SUPPORTED;
      }

      out->device_type = static_cast<int>(dev_info & kDeviceTypeMask);
      out->coupled_sink_at_source = (dev_info & kCoupledSinkAtSourceBit) != 0;
      out->coupled_sink_at_sink = (dev_info & kCoupledSinkAtSinkBit) != 0;
      out->session_available = (session_bits == kSessionAvailableValue);
      out->content_protection = (dev_info & kContentProtectionBit) != 0;
      out->control_port = static_cast<int>(ctrl_port);
      out->max_throughput = static_cast<int>(max_tp);
    } else if (entry.id == kWfdSubelemR2DeviceInfo) {
      uint16_t r2_info = (static_cast<uint16_t>(entry.payload[0]) << 8) |
                         static_cast<uint16_t>(entry.payload[1]);
      if ((r2_info & ~kR2DeviceTypeMask) != 0) {
        return NOT_SUPPORTED;
      }
      out->has_r2 = true;
      out->r2_device_type = static_cast<int>(r2_info & kR2DeviceTypeMask);
    } else {
      // Android WifiP2pWfdInfo does not allow configuring arbitrary raw WFD
      // subelements (e.g. Associated BSSID, Coupled Sink Info, Extended Capab).
      return NOT_SUPPORTED;
    }
  }

  if (!has_dev_info) {
    // WifiP2pWfdInfo requires Device Info subelement 0 when enabling WFD.
    return NOT_SUPPORTED;
  }

  out->enabled = true;
  return OK;
}

std::vector<uint8_t> BuildWfdSubelementsFromAndroid(uint16_t device_info,
                                                    uint16_t control_port,
                                                    uint16_t max_throughput,
                                                    bool has_r2,
                                                    uint16_t r2_device_info) {
  std::vector<WfdSubelementEntry> entries;
  WfdSubelementEntry dev_entry;
  dev_entry.id = kWfdSubelemDeviceInfo;
  dev_entry.payload = {
      static_cast<uint8_t>((device_info >> 8) & 0xff),
      static_cast<uint8_t>(device_info & 0xff),
      static_cast<uint8_t>((control_port >> 8) & 0xff),
      static_cast<uint8_t>(control_port & 0xff),
      static_cast<uint8_t>((max_throughput >> 8) & 0xff),
      static_cast<uint8_t>(max_throughput & 0xff),
  };
  entries.push_back(std::move(dev_entry));

  if (has_r2) {
    WfdSubelementEntry r2_entry;
    r2_entry.id = kWfdSubelemR2DeviceInfo;
    r2_entry.payload = {
        static_cast<uint8_t>((r2_device_info >> 8) & 0xff),
        static_cast<uint8_t>(r2_device_info & 0xff),
    };
    entries.push_back(std::move(r2_entry));
  }
  return SerializeWfdSubelements(entries);
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
