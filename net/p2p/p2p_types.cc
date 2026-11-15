/*
 * p2p_types.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/p2p/p2p_types.h"

#include <cctype>

namespace ave {
namespace base {
namespace net {
namespace p2p {

const char* P2PStateToString(P2PState state) {
  switch (state) {
    case P2PState::kUninitialized:
      return "Uninitialized";
    case P2PState::kIdle:
      return "Idle";
    case P2PState::kConnecting:
      return "Connecting";
    case P2PState::kGroupFormed:
      return "GroupFormed";
    case P2PState::kConnected:
      return "Connected";
    case P2PState::kDisconnecting:
      return "Disconnecting";
  }
  return "Unknown";
}

const char* P2PGroupRoleToString(P2PGroupRole role) {
  switch (role) {
    case P2PGroupRole::kOwner:
      return "GO";
    case P2PGroupRole::kClient:
      return "GC";
  }
  return "Unknown";
}

const char* P2PWpsMethodToString(P2PWpsMethod method) {
  switch (method) {
    case P2PWpsMethod::kPbc:
      return "PBC";
    case P2PWpsMethod::kDisplay:
      return "Display";
    case P2PWpsMethod::kKeypad:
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

}  // namespace p2p
}  // namespace net
}  // namespace base
}  // namespace ave
