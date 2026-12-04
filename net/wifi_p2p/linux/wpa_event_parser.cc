/*
 * wpa_event_parser.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/linux/wpa_event_parser.h"

#include <cctype>
#include <cstdlib>
#include <sstream>
#include <string_view>
#include <unordered_map>

#include "base/net/wifi_p2p/wfd_subelements.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

namespace {

std::string_view Trim(std::string_view sv) {
  while (!sv.empty() &&
         std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() &&
         std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
    sv.remove_suffix(1);
  }
  return sv;
}

struct TokenizedParams {
  std::vector<std::string> positional;
  std::unordered_map<std::string, std::string> kv;
};

// Tokenizes space-separated arguments while preserving quoted values such as
// `name='My Phone'` and `ssid="DIRECT-xy-Test AP"`.
TokenizedParams TokenizeEventBody(std::string_view body) {
  TokenizedParams out;
  size_t i = 0;
  const size_t n = body.size();

  while (i < n) {
    while (i < n && std::isspace(static_cast<unsigned char>(body[i])) != 0) {
      ++i;
    }
    if (i >= n) {
      break;
    }

    std::string token;
    size_t eq_pos = std::string::npos;
    char quote = '\0';

    while (i < n) {
      char c = body[i];
      if (quote != '\0') {
        if (c == '\\' && i + 1 < n) {
          token.push_back(body[i + 1]);
          i += 2;
          continue;
        }
        if (c == quote) {
          quote = '\0';
          ++i;
          continue;
        }
        token.push_back(c);
        ++i;
      } else {
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
          break;
        }
        if (c == '=' && eq_pos == std::string::npos) {
          eq_pos = token.size();
          token.push_back(c);
          ++i;
          if (i < n && (body[i] == '\'' || body[i] == '"')) {
            quote = body[i];
            ++i;
          }
          continue;
        }
        if (c == '\'' || c == '"') {
          quote = c;
          ++i;
          continue;
        }
        token.push_back(c);
        ++i;
      }
    }

    if (eq_pos != std::string::npos && eq_pos > 0) {
      std::string key = token.substr(0, eq_pos);
      std::string val = token.substr(eq_pos + 1);
      out.kv[std::move(key)] = std::move(val);
    } else if (!token.empty()) {
      out.positional.push_back(std::move(token));
    }
  }
  return out;
}

uint32_t ParseUint32Auto(const std::string& str, uint32_t fallback = 0) {
  if (str.empty()) {
    return fallback;
  }
  char* end = nullptr;
  unsigned long val = std::strtoul(str.c_str(), &end, 0);
  if (end == str.c_str()) {
    return fallback;
  }
  return static_cast<uint32_t>(val);
}

int ParseIntAuto(const std::string& str, int fallback = 0) {
  if (str.empty()) {
    return fallback;
  }
  char* end = nullptr;
  long val = std::strtol(str.c_str(), &end, 0);
  if (end == str.c_str()) {
    return fallback;
  }
  return static_cast<int>(val);
}

std::string NormalizeOrEmpty(const std::string& candidate) {
  std::string norm;
  if (NormalizeMacAddress(candidate, &norm)) {
    return norm;
  }
  return "";
}

WifiP2pWpsMethod WpsMethodFromDevPasswdId(uint32_t id) {
  // WPS Device Password IDs (IEEE P2P / WSC):
  // 0 = Default (PIN), 1 = User-specified (Keypad), 4 = PushButton (PBC),
  // 5 = Registrar-specified (Display).
  switch (id) {
    case 4:
      return WifiP2pWpsMethod::kPbc;
    case 1:
      return WifiP2pWpsMethod::kKeypad;
    case 5:
    case 0:
      return WifiP2pWpsMethod::kDisplay;
    default:
      return WifiP2pWpsMethod::kPbc;
  }
}

WifiP2pWpsMethod WpsMethodFromString(const std::string& method) {
  if (method == "PBC" || method == "pbc") {
    return WifiP2pWpsMethod::kPbc;
  }
  if (method == "Display" || method == "display") {
    return WifiP2pWpsMethod::kDisplay;
  }
  if (method == "Keypad" || method == "keypad") {
    return WifiP2pWpsMethod::kKeypad;
  }
  return WifiP2pWpsMethod::kPbc;
}

}  // namespace

WpaParsedEvent ParseWpaEvent(const std::string& raw_message) {
  WpaParsedEvent ev;
  std::string_view sv = Trim(raw_message);
  if (sv.empty()) {
    return ev;
  }

  // Strip optional `IFNAME=<iface> ` prefix emitted on global control sockets.
  constexpr std::string_view kIfnamePrefix = "IFNAME=";
  if (sv.substr(0, kIfnamePrefix.size()) == kIfnamePrefix) {
    sv.remove_prefix(kIfnamePrefix.size());
    size_t sp = sv.find(' ');
    if (sp == std::string_view::npos) {
      return ev;
    }
    ev.source_interface = std::string(sv.substr(0, sp));
    sv = Trim(sv.substr(sp + 1));
  }

  // Strip optional `<priority>` prefix such as `<3>`.
  if (!sv.empty() && sv.front() == '<') {
    size_t close = sv.find('>');
    if (close != std::string_view::npos && close <= 4) {
      std::string sev_str(sv.substr(1, close - 1));
      ev.severity = ParseIntAuto(sev_str, -1);
      sv = Trim(sv.substr(close + 1));
    }
  }

  size_t sp = sv.find(' ');
  std::string_view event_name =
      (sp == std::string_view::npos) ? sv : sv.substr(0, sp);
  std::string_view rest =
      (sp == std::string_view::npos) ? std::string_view{} : sv.substr(sp + 1);
  TokenizedParams params = TokenizeEventBody(rest);

  if (event_name == "P2P-DEVICE-FOUND") {
    ev.type = WpaEventType::kDeviceFound;
    std::string pos_mac =
        params.positional.empty() ? "" : NormalizeOrEmpty(params.positional[0]);
    std::string dev_mac = NormalizeOrEmpty(params.kv["p2p_dev_addr"]);
    ev.peer.device_address = !dev_mac.empty() ? dev_mac : pos_mac;
    if (!pos_mac.empty() && pos_mac != ev.peer.device_address) {
      ev.peer.interface_address = pos_mac;
    }
    ev.peer.device_name = params.kv["name"];
    ev.peer.config_methods =
        static_cast<uint16_t>(ParseUint32Auto(params.kv["config_methods"], 0));
    ev.peer.device_capability =
        static_cast<uint8_t>(ParseUint32Auto(params.kv["dev_capab"], 0));
    ev.peer.group_capability =
        static_cast<uint8_t>(ParseUint32Auto(params.kv["group_capab"], 0));
    ev.peer.wfd_subelements = BuildWfdSubelementsFromWpaEventHex(
        params.kv["wfd_dev_info"], params.kv["wfd_r2_dev_info"]);
    ev.peer_address = ev.peer.device_address;
  } else if (event_name == "P2P-DEVICE-LOST") {
    ev.type = WpaEventType::kDeviceLost;
    std::string dev_mac = NormalizeOrEmpty(params.kv["p2p_dev_addr"]);
    if (dev_mac.empty() && !params.positional.empty()) {
      dev_mac = NormalizeOrEmpty(params.positional[0]);
    }
    ev.peer_address = dev_mac;
    ev.peer.device_address = dev_mac;
  } else if (event_name == "P2P-FIND-STOPPED") {
    ev.type = WpaEventType::kFindStopped;
  } else if (event_name == "P2P-PROV-DISC-PBC-REQ") {
    ev.type = WpaEventType::kProvDiscPbcReq;
    ev.wps_method = WifiP2pWpsMethod::kPbc;
    std::string dev_mac = NormalizeOrEmpty(params.kv["p2p_dev_addr"]);
    if (dev_mac.empty() && !params.positional.empty()) {
      dev_mac = NormalizeOrEmpty(params.positional[0]);
    }
    ev.peer_address = dev_mac;
    ev.peer_name = params.kv["name"];
  } else if (event_name == "P2P-PROV-DISC-SHOW-PIN") {
    ev.type = WpaEventType::kProvDiscShowPin;
    ev.wps_method = WifiP2pWpsMethod::kDisplay;
    std::string dev_mac = NormalizeOrEmpty(params.kv["p2p_dev_addr"]);
    if (!params.positional.empty() && dev_mac.empty()) {
      dev_mac = NormalizeOrEmpty(params.positional[0]);
    }
    if (params.positional.size() >= 2) {
      ev.pin = params.positional[1];
    }
    ev.peer_address = dev_mac;
    ev.peer_name = params.kv["name"];
  } else if (event_name == "P2P-PROV-DISC-ENTER-PIN") {
    ev.type = WpaEventType::kProvDiscEnterPin;
    ev.wps_method = WifiP2pWpsMethod::kKeypad;
    std::string dev_mac = NormalizeOrEmpty(params.kv["p2p_dev_addr"]);
    if (!params.positional.empty() && dev_mac.empty()) {
      dev_mac = NormalizeOrEmpty(params.positional[0]);
    }
    ev.peer_address = dev_mac;
    ev.peer_name = params.kv["name"];
  } else if (event_name == "P2P-PROV-DISC-FAILURE") {
    ev.type = WpaEventType::kProvDiscFailure;
    ev.peer_address = NormalizeOrEmpty(params.kv["p2p_dev_addr"]);
    ev.status_code = ParseIntAuto(params.kv["status"], -1);
  } else if (event_name == "P2P-GO-NEG-REQUEST") {
    ev.type = WpaEventType::kGoNegRequest;
    if (!params.positional.empty()) {
      ev.peer_address = NormalizeOrEmpty(params.positional[0]);
    }
    uint32_t passwd_id = ParseUint32Auto(params.kv["dev_passwd_id"], 4);
    ev.wps_method = WpsMethodFromDevPasswdId(passwd_id);
    ev.go_intent = ParseIntAuto(params.kv["go_intent"], -1);
  } else if (event_name == "P2P-GO-NEG-SUCCESS") {
    ev.type = WpaEventType::kGoNegSuccess;
    ev.role = (params.kv["role"] == "GO") ? WifiP2pGroupRole::kOwner
                                          : WifiP2pGroupRole::kClient;
    ev.frequency_mhz = ParseIntAuto(params.kv["freq"], 0);
    ev.peer_address = NormalizeOrEmpty(params.kv["peer_dev"]);
    ev.peer_interface_address = NormalizeOrEmpty(params.kv["peer_iface"]);
    ev.wps_method = WpsMethodFromString(params.kv["wps_method"]);
  } else if (event_name == "P2P-GO-NEG-FAILURE") {
    ev.type = WpaEventType::kGoNegFailure;
    ev.status_code = ParseIntAuto(params.kv["status"], -1);
  } else if (event_name == "P2P-GROUP-FORMATION-SUCCESS") {
    ev.type = WpaEventType::kGroupFormationSuccess;
  } else if (event_name == "P2P-GROUP-FORMATION-FAILURE") {
    ev.type = WpaEventType::kGroupFormationFailure;
  } else if (event_name == "P2P-GROUP-STARTED") {
    ev.type = WpaEventType::kGroupStarted;
    if (!params.positional.empty()) {
      ev.group_interface = params.positional[0];
    }
    if (params.positional.size() >= 2) {
      ev.role = (params.positional[1] == "GO") ? WifiP2pGroupRole::kOwner
                                               : WifiP2pGroupRole::kClient;
    }
    ev.ssid = params.kv["ssid"];
    ev.frequency_mhz = ParseIntAuto(params.kv["freq"], 0);
    ev.go_device_address = NormalizeOrEmpty(params.kv["go_dev_addr"]);
  } else if (event_name == "P2P-GROUP-REMOVED") {
    ev.type = WpaEventType::kGroupRemoved;
    if (!params.positional.empty()) {
      ev.group_interface = params.positional[0];
    }
    if (params.positional.size() >= 2) {
      ev.role = (params.positional[1] == "GO") ? WifiP2pGroupRole::kOwner
                                               : WifiP2pGroupRole::kClient;
    }
    ev.removal_reason = params.kv["reason"];
  } else if (event_name == "AP-STA-CONNECTED") {
    ev.type = WpaEventType::kApStaConnected;
    if (!params.positional.empty()) {
      ev.sta_interface_address = NormalizeOrEmpty(params.positional[0]);
    }
    ev.sta_p2p_device_address = NormalizeOrEmpty(params.kv["p2p_dev_addr"]);
    ev.sta_ip_address = params.kv["ip_addr"];
  } else if (event_name == "AP-STA-DISCONNECTED") {
    ev.type = WpaEventType::kApStaDisconnected;
    if (!params.positional.empty()) {
      ev.sta_interface_address = NormalizeOrEmpty(params.positional[0]);
    }
    ev.sta_p2p_device_address = NormalizeOrEmpty(params.kv["p2p_dev_addr"]);
  } else if (event_name == "CTRL-EVENT-TERMINATING") {
    ev.type = WpaEventType::kTerminating;
  }

  return ev;
}

WpaStatusInfo ParseWpaStatusResponse(const std::string& response) {
  WpaStatusInfo info;
  std::istringstream iss(response);
  std::string line;
  while (std::getline(iss, line)) {
    std::string_view sv = Trim(line);
    size_t eq = sv.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    std::string key(sv.substr(0, eq));
    std::string val(sv.substr(eq + 1));
    if (key == "address") {
      info.address = NormalizeOrEmpty(val);
    } else if (key == "p2p_device_address") {
      info.p2p_device_address = NormalizeOrEmpty(val);
    } else if (key == "wpa_state") {
      info.wpa_state = val;
    } else if (key == "ip_address") {
      info.ip_address = val;
    }
  }
  return info;
}

bool ParseWpaPeerResponse(const std::string& response, WpaPeerDetail* out) {
  if (!out) {
    return false;
  }
  *out = WpaPeerDetail{};
  std::string trimmed(Trim(response));
  if (trimmed.empty() || trimmed == "FAIL" ||
      trimmed.rfind("UNKNOWN COMMAND", 0) == 0) {
    return false;
  }

  std::istringstream iss(response);
  std::string line;
  bool first_line = true;
  while (std::getline(iss, line)) {
    std::string_view sv = Trim(line);
    if (sv.empty()) {
      continue;
    }
    if (first_line) {
      first_line = false;
      std::string mac = NormalizeOrEmpty(std::string(sv));
      if (!mac.empty()) {
        out->device_address = mac;
        continue;
      }
    }
    size_t eq = sv.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    std::string key(sv.substr(0, eq));
    std::string val(sv.substr(eq + 1));
    if (key == "device_name") {
      out->device_name = val;
    } else if (key == "intended_addr") {
      std::string mac = NormalizeOrEmpty(val);
      if (!mac.empty() && mac != "00:00:00:00:00:00") {
        out->intended_address = mac;
      }
    } else if (key == "config_methods") {
      out->config_methods = static_cast<uint16_t>(ParseUint32Auto(val, 0));
    } else if (key == "dev_capab") {
      out->dev_capab = static_cast<uint8_t>(ParseUint32Auto(val, 0));
    } else if (key == "group_capab") {
      out->group_capab = static_cast<uint8_t>(ParseUint32Auto(val, 0));
    } else if (key == "wfd_subelems") {
      std::vector<uint8_t> raw;
      if (HexToBytes(val, &raw)) {
        std::vector<WfdSubelementEntry> entries;
        if (ParseWfdSubelements(raw, &entries) == OK) {
          out->wfd_subelements = std::move(raw);
        }
      }
    }
  }
  return !out->device_address.empty();
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
