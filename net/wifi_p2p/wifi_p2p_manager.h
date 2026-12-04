/*
 * wifi_p2p_manager.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_WIFI_P2P_MANAGER_H_
#define BASE_NET_WIFI_P2P_WIFI_P2P_MANAGER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/errors.h"
#include "base/net/wifi_p2p/wifi_p2p_observer.h"
#include "base/net/wifi_p2p/wifi_p2p_types.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

class WifiP2pManager {
 public:
  // Creates the platform-specific WifiP2pManager instance (Linux or Android).
  static std::unique_ptr<WifiP2pManager> Create(
      const WifiP2pConfig& config = {});

  virtual ~WifiP2pManager() = default;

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
  // request was accepted; progress is delivered via WifiP2pObserver.
  virtual status_t Connect(const WifiP2pConnectConfig& config) = 0;

  // Authorizes an inbound P2P connection previously reported via
  // WifiP2pObserver::OnConnectionRequested(). Returns NOT_SUPPORTED on
  // platforms that delegate inbound authorization exclusively to system UI.
  virtual status_t AcceptConnection(const std::string& peer_address,
                                    const std::string& pin = "") = 0;

  virtual status_t CancelConnect() = 0;
  virtual status_t Disconnect() = 0;

  virtual std::vector<WifiP2pPeer> GetPeers() const = 0;
  virtual WifiP2pLocalDevice GetLocalDevice() const = 0;
  virtual WifiP2pState GetState() const = 0;
  virtual bool IsDiscovering() const = 0;
  virtual bool IsListening() const = 0;
  virtual std::optional<WifiP2pGroup> GetCurrentGroup() const = 0;
  virtual std::optional<WifiP2pConnection> GetCurrentConnection() const = 0;

  // Registers or clears the observer. Passing nullptr synchronously detaches
  // the observer so no callbacks can invoke it after SetObserver(nullptr)
  // returns.
  virtual void SetObserver(WifiP2pObserver* observer) = 0;
};

}  // namespace wifi_p2p
}  // namespace net

using net::wifi_p2p::WifiP2pManager;

}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_WIFI_P2P_MANAGER_H_
