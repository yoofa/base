/*
 * p2p_manager.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_P2P_P2P_MANAGER_H_
#define BASE_NET_P2P_P2P_MANAGER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/errors.h"
#include "base/net/p2p/p2p_observer.h"
#include "base/net/p2p/p2p_types.h"

namespace ave {
namespace base {
namespace net {
namespace p2p {

class P2PManager {
 public:
  // Creates the platform-specific P2PManager instance (Linux or Android).
  static std::unique_ptr<P2PManager> Create(const P2PConfig& config = {});

  virtual ~P2PManager() = default;

  virtual status_t Initialize() = 0;
  virtual void Shutdown() = 0;

  virtual status_t SetDeviceName(const std::string& name) = 0;

  // Configures local Wi-Fi Display (WFD) subelements using the unified byte
  // format: concatenated [subelem_id (1B)][be16_length (2B)][payload].
  // Passing an empty vector disables WFD advertising and clears subelements.
  virtual status_t SetWfdSubelements(const std::vector<uint8_t>& data) = 0;
  virtual std::vector<uint8_t> GetWfdSubelements() const = 0;

  virtual status_t StartDiscovery() = 0;
  virtual status_t StopDiscovery() = 0;

  virtual status_t StartListen() = 0;
  virtual status_t StopListen() = 0;

  // Initiates an asynchronous P2P connection. Returning OK indicates the
  // request was accepted; progress is delivered via P2PObserver.
  virtual status_t Connect(const P2PConnectConfig& config) = 0;

  // Authorizes an inbound P2P connection previously reported via
  // P2PObserver::OnConnectionRequested(). Returns NOT_SUPPORTED on platforms
  // that delegate inbound authorization exclusively to system UI.
  virtual status_t AcceptConnection(const std::string& peer_address,
                                    const std::string& pin = "") = 0;

  virtual status_t CancelConnect() = 0;
  virtual status_t Disconnect() = 0;

  virtual std::vector<P2PPeer> GetPeers() const = 0;
  virtual P2PLocalDevice GetLocalDevice() const = 0;
  virtual P2PState GetState() const = 0;
  virtual bool IsDiscovering() const = 0;
  virtual bool IsListening() const = 0;
  virtual std::optional<P2PGroup> GetCurrentGroup() const = 0;
  virtual std::optional<P2PConnection> GetCurrentConnection() const = 0;

  // Registers or clears the observer. Passing nullptr synchronously detaches
  // the observer so no callbacks can invoke it after SetObserver(nullptr)
  // returns.
  virtual void SetObserver(P2PObserver* observer) = 0;
};

}  // namespace p2p
}  // namespace net

using net::p2p::P2PManager;

}  // namespace base
}  // namespace ave

#endif  // BASE_NET_P2P_P2P_MANAGER_H_
