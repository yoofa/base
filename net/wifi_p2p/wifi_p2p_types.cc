/*
 * wifi_p2p_types.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/wifi_p2p_types.h"

#include <cctype>

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

const char* WifiP2pStateToString(WifiP2pState state) {
  switch (state) {
    case WifiP2pState::kUninitialized:
      return "Uninitialized";
    case WifiP2pState::kIdle:
      return "Idle";
    case WifiP2pState::kConnecting:
      return "Connecting";
    case WifiP2pState::kGroupFormed:
      return "GroupFormed";
    case WifiP2pState::kConnected:
      return "Connected";
    case WifiP2pState::kDisconnecting:
      return "Disconnecting";
  }
  return "Unknown";
}

const char* WifiP2pGroupRoleToString(WifiP2pGroupRole role) {
  switch (role) {
    case WifiP2pGroupRole::kOwner:
      return "GO";
    case WifiP2pGroupRole::kClient:
      return "GC";
  }
  return "Unknown";
}

const char* WifiP2pWpsMethodToString(WifiP2pWpsMethod method) {
  switch (method) {
    case WifiP2pWpsMethod::kPbc:
      return "PBC";
    case WifiP2pWpsMethod::kDisplay:
      return "Display";
    case WifiP2pWpsMethod::kKeypad:
      return "Keypad";
  }
  return "Unknown";
}

bool NormalizeMacAddress(const std::string& input, std::string* normalized) {
  if (input.size() != 17) {
    return false;
  }
  std::string out;
  out.reserve(17);
  for (size_t i = 0; i < 17; ++i) {
    if (i % 3 == 2) {
      if (input[i] != ':') {
        return false;
      }
      out.push_back(':');
    } else {
      unsigned char ch = static_cast<unsigned char>(input[i]);
      if (!std::isxdigit(ch)) {
        return false;
      }
      out.push_back(static_cast<char>(std::tolower(ch)));
    }
  }
  if (normalized) {
    *normalized = std::move(out);
  }
  return true;
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
