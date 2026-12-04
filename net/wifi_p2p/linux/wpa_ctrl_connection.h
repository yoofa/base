/*
 * wpa_ctrl_connection.h
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef BASE_NET_WIFI_P2P_LINUX_WPA_CTRL_CONNECTION_H_
#define BASE_NET_WIFI_P2P_LINUX_WPA_CTRL_CONNECTION_H_

#include <memory>
#include <mutex>
#include <string>

#include "base/errors.h"

struct wpa_ctrl;

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

// Abstract interface over a wpa_supplicant control socket pair (Command +
// Event) or a single Event-only monitor socket (for dynamically spawned group
// ifaces).
class WpaCtrlChannel {
 public:
  virtual ~WpaCtrlChannel() = default;

  // Opens both Command and Event connections to `ctrl_path` and attaches the
  // Event connection.
  virtual status_t Open(const std::string& ctrl_path) = 0;

  // Opens only an attached Event connection (used for group interfaces such as
  // `/run/wpa_supplicant/p2p-wlan0-0`).
  virtual status_t OpenEventOnly(const std::string& ctrl_path) = 0;

  virtual void Close() = 0;

  // Sends a synchronous request over the Command connection.
  virtual status_t Request(const std::string& command, std::string* reply) = 0;

  // Returns the selectable/epollable file descriptor of the Event connection,
  // or -1 when closed.
  virtual int GetEventFd() const = 0;

  // Reads the next pending event message without blocking. Returns true when an
  // event was read into `*event_out`, false when no more pending messages
  // exist. Sets `*fatal_error = true` if the control socket broke.
  virtual bool ReceiveEvent(std::string* event_out, bool* fatal_error) = 0;
};

class WpaCtrlChannelFactory {
 public:
  virtual ~WpaCtrlChannelFactory() = default;
  virtual std::unique_ptr<WpaCtrlChannel> CreateChannel() = 0;
};

// Production implementation backed by upstream `wpa_ctrl` UNIX domain sockets.
class WpaCtrlConnection final : public WpaCtrlChannel {
 public:
  WpaCtrlConnection();
  ~WpaCtrlConnection() override;

  WpaCtrlConnection(const WpaCtrlConnection&) = delete;
  WpaCtrlConnection& operator=(const WpaCtrlConnection&) = delete;

  status_t Open(const std::string& ctrl_path) override;
  status_t OpenEventOnly(const std::string& ctrl_path) override;
  void Close() override;
  status_t Request(const std::string& command, std::string* reply) override;
  int GetEventFd() const override;
  bool ReceiveEvent(std::string* event_out, bool* fatal_error) override;

 private:
  mutable std::mutex cmd_mutex_;
  struct wpa_ctrl* cmd_ctrl_ = nullptr;

  mutable std::mutex event_mutex_;
  struct wpa_ctrl* event_ctrl_ = nullptr;
  bool event_attached_ = false;
};

std::unique_ptr<WpaCtrlChannelFactory> CreateDefaultWpaCtrlChannelFactory();

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave

#endif  // BASE_NET_WIFI_P2P_LINUX_WPA_CTRL_CONNECTION_H_
