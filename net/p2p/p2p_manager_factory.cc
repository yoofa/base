/*
 * p2p_manager_factory.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/p2p/p2p_manager.h"

#if defined(AVE_ANDROID) || defined(__ANDROID__)
#include "base/net/p2p/android/android_p2p_manager.h"
#elif defined(__linux__)
#include "base/net/p2p/linux/linux_p2p_manager.h"
#endif

namespace ave {
namespace base {
namespace net {
namespace p2p {

std::unique_ptr<P2PManager> P2PManager::Create(const P2PConfig& config) {
#if defined(AVE_ANDROID) || defined(__ANDROID__)
  return std::make_unique<AndroidP2PManager>(config);
#elif defined(__linux__)
  return std::make_unique<LinuxP2PManager>(config);
#else
  (void)config;
  return nullptr;
#endif
}

}  // namespace p2p
}  // namespace net
}  // namespace base
}  // namespace ave
