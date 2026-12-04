/*
 * wifi_p2p_observer.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_WIFI_P2P_OBSERVER_H_
#define BASE_NET_WIFI_P2P_WIFI_P2P_OBSERVER_H_

#include <vector>

#include "base/errors.h"
#include "base/net/wifi_p2p/wifi_p2p_types.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

class WifiP2pObserver {
 public:
  virtual ~WifiP2pObserver() = default;

  // Fired when the discovered peer list changes (added, updated, or lost).
  virtual void OnPeersChanged(const std::vector<WifiP2pPeer>& peers) = 0;

  // Fired when a remote peer requests an inbound P2P connection.
  virtual void OnConnectionRequested(
      const WifiP2pConnectionRequest& request) = 0;

  // Fired when the Wi-Fi Direct group has been formed (L2 ready, IP pending).
  virtual void OnGroupStarted(const WifiP2pGroup& group) = 0;

  // Fired only after BOTH local_ip and target peer_ip are confirmed and ready
  // for TCP/UDP socket creation. Never merged with OnGroupStarted().
  virtual void OnConnectionReady(const WifiP2pConnection& connection) = 0;

  // Fired when an active P2P group/connection is torn down or cancelled back to
  // Idle.
  virtual void OnDisconnected() = 0;

  // Fired when an asynchronous P2P operation fails (e.g. negotiation failure,
  // IP timeout, permission denied, NOT_SUPPORTED, or channel loss).
  virtual void OnError(status_t error) = 0;

  // Optional notifications with default no-op implementations.
  virtual void OnDiscoveryStateChanged(bool /*discovering*/) {}
  virtual void OnListenStateChanged(bool /*listening*/) {}
  virtual void OnLocalDeviceChanged(const WifiP2pLocalDevice& /*device*/) {}
};

}  // namespace wifi_p2p
}  // namespace net

using net::wifi_p2p::WifiP2pObserver;

}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_WIFI_P2P_OBSERVER_H_
