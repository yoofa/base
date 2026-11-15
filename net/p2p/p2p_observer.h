/*
 * p2p_observer.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_P2P_P2P_OBSERVER_H_
#define BASE_NET_P2P_P2P_OBSERVER_H_

#include <vector>

#include "base/errors.h"
#include "base/net/p2p/p2p_types.h"

namespace ave {
namespace base {
namespace net {
namespace p2p {

class P2PObserver {
 public:
  virtual ~P2PObserver() = default;

  // Fired when the discovered peer list changes (added, updated, or lost).
  virtual void OnPeersChanged(const std::vector<P2PPeer>& peers) = 0;

  // Fired when a remote peer requests an inbound P2P connection.
  virtual void OnConnectionRequested(const P2PConnectionRequest& request) = 0;

  // Fired when the Wi-Fi Direct group has been formed (L2 ready, IP pending).
  virtual void OnGroupStarted(const P2PGroup& group) = 0;

  // Fired only after BOTH local_ip and target peer_ip are confirmed and ready
  // for TCP/UDP socket creation. Never merged with OnGroupStarted().
  virtual void OnConnectionReady(const P2PConnection& connection) = 0;

  // Fired when an active P2P group/connection is torn down or cancelled back to
  // Idle.
  virtual void OnDisconnected() = 0;

  // Fired when an asynchronous P2P operation fails (e.g. negotiation failure,
  // IP timeout, permission denied, NOT_SUPPORTED, or channel loss).
  virtual void OnError(status_t error) = 0;

  // Optional notifications with default no-op implementations.
  virtual void OnDiscoveryStateChanged(bool /*discovering*/) {}
  virtual void OnListenStateChanged(bool /*listening*/) {}
  virtual void OnLocalDeviceChanged(const P2PLocalDevice& /*device*/) {}
};

}  // namespace p2p
}  // namespace net

using net::p2p::P2PObserver;

}  // namespace base
}  // namespace ave

#endif  // BASE_NET_P2P_P2P_OBSERVER_H_
