/*
 * wifi_p2p_manager_factory.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/wifi_p2p_manager.h"

#if defined(AVE_ANDROID) || defined(__ANDROID__)
#include "base/net/wifi_p2p/android/android_wifi_p2p_manager.h"
#elif defined(__linux__)
#include "base/net/wifi_p2p/linux/linux_wifi_p2p_manager.h"
#endif

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

std::unique_ptr<WifiP2pManager> WifiP2pManager::Create(
    const WifiP2pConfig& config) {
#if defined(AVE_ANDROID) || defined(__ANDROID__)
  return std::make_unique<AndroidWifiP2pManager>(config);
#elif defined(__linux__)
  return std::make_unique<LinuxWifiP2pManager>(config);
#else
  (void)config;
  return nullptr;
#endif
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
