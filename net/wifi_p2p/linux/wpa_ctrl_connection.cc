/*
 * wpa_ctrl_connection.cc
 * Copyright (C) 2026 youfa.song <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/wifi_p2p/linux/wpa_ctrl_connection.h"

#include <cerrno>
#include <vector>

#include "base/logging.h"
#include "wpa_ctrl.h"

namespace ave {
namespace base {
namespace net {
namespace wifi_p2p {

namespace {

constexpr size_t kMaxWpaReplyBytes = 8192;

status_t MapErrnoToStatus(int err) {
  if (err == EACCES || err == EPERM) {
    return PERMISSION_DENIED;
  }
  if (err == ENOENT) {
    return NAME_NOT_FOUND;
  }
  return NO_INIT;
}

class DefaultWpaCtrlChannelFactory final : public WpaCtrlChannelFactory {
 public:
  std::unique_ptr<WpaCtrlChannel> CreateChannel() override {
    return std::make_unique<WpaCtrlConnection>();
  }
};

}  // namespace

WpaCtrlConnection::WpaCtrlConnection() = default;

WpaCtrlConnection::~WpaCtrlConnection() {
  Close();
}

status_t WpaCtrlConnection::Open(const std::string& ctrl_path) {
  if (ctrl_path.empty()) {
    return BAD_VALUE;
  }
  Close();

  struct wpa_ctrl* cmd = wpa_ctrl_open(ctrl_path.c_str());
  if (!cmd) {
    int err = errno;
    AVE_LOG(LS_ERROR) << "Failed to open wpa_ctrl command socket at "
                      << ctrl_path << ", errno=" << err;
    return MapErrnoToStatus(err);
  }

  struct wpa_ctrl* ev = wpa_ctrl_open(ctrl_path.c_str());
  if (!ev) {
    int err = errno;
    AVE_LOG(LS_ERROR) << "Failed to open wpa_ctrl event socket at " << ctrl_path
                      << ", errno=" << err;
    wpa_ctrl_close(cmd);
    return MapErrnoToStatus(err);
  }

  int attach_ret = wpa_ctrl_attach(ev);
  if (attach_ret != 0) {
    AVE_LOG(LS_ERROR) << "Failed to attach wpa_ctrl event socket at "
                      << ctrl_path << ", ret=" << attach_ret;
    wpa_ctrl_close(ev);
    wpa_ctrl_close(cmd);
    return (attach_ret == -2) ? TIMED_OUT : FAILED_TRANSACTION;
  }

  {
    std::lock_guard<std::mutex> cmd_lock(cmd_mutex_);
    cmd_ctrl_ = cmd;
  }
  {
    std::lock_guard<std::mutex> ev_lock(event_mutex_);
    event_ctrl_ = ev;
    event_attached_ = true;
  }
  return OK;
}

status_t WpaCtrlConnection::OpenEventOnly(const std::string& ctrl_path) {
  if (ctrl_path.empty()) {
    return BAD_VALUE;
  }
  Close();

  struct wpa_ctrl* ev = wpa_ctrl_open(ctrl_path.c_str());
  if (!ev) {
    return MapErrnoToStatus(errno);
  }
  if (wpa_ctrl_attach(ev) != 0) {
    wpa_ctrl_close(ev);
    return FAILED_TRANSACTION;
  }

  std::lock_guard<std::mutex> ev_lock(event_mutex_);
  event_ctrl_ = ev;
  event_attached_ = true;
  return OK;
}

void WpaCtrlConnection::Close() {
  {
    std::lock_guard<std::mutex> ev_lock(event_mutex_);
    if (event_ctrl_) {
      if (event_attached_) {
        wpa_ctrl_detach(event_ctrl_);
        event_attached_ = false;
      }
      wpa_ctrl_close(event_ctrl_);
      event_ctrl_ = nullptr;
    }
  }
  {
    std::lock_guard<std::mutex> cmd_lock(cmd_mutex_);
    if (cmd_ctrl_) {
      wpa_ctrl_close(cmd_ctrl_);
      cmd_ctrl_ = nullptr;
    }
  }
}

status_t WpaCtrlConnection::Request(const std::string& command,
                                    std::string* reply) {
  std::lock_guard<std::mutex> cmd_lock(cmd_mutex_);
  if (!cmd_ctrl_) {
    return NO_INIT;
  }

  std::vector<char> buf(kMaxWpaReplyBytes, '\0');
  size_t reply_len = buf.size() - 1;
  int ret = wpa_ctrl_request(cmd_ctrl_, command.c_str(), command.size(),
                             buf.data(), &reply_len, nullptr);
  if (ret == -2) {
    AVE_LOG(LS_WARNING) << "wpa_ctrl_request timed out: " << command;
    return TIMED_OUT;
  }
  if (ret < 0) {
    AVE_LOG(LS_ERROR) << "wpa_ctrl_request failed: " << command;
    return DEAD_OBJECT;
  }

  std::string out(buf.data(), reply_len);
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
    out.pop_back();
  }
  if (reply) {
    *reply = out;
  }
  if (out == "UNKNOWN COMMAND") {
    return NOT_SUPPORTED;
  }
  if (out.rfind("FAIL", 0) == 0) {
    return FAILED_TRANSACTION;
  }
  return OK;
}

int WpaCtrlConnection::GetEventFd() const {
  std::lock_guard<std::mutex> ev_lock(event_mutex_);
  if (!event_ctrl_) {
    return -1;
  }
  return wpa_ctrl_get_fd(event_ctrl_);
}

bool WpaCtrlConnection::ReceiveEvent(std::string* event_out,
                                     bool* fatal_error) {
  if (fatal_error) {
    *fatal_error = false;
  }
  std::lock_guard<std::mutex> ev_lock(event_mutex_);
  if (!event_ctrl_) {
    if (fatal_error) {
      *fatal_error = true;
    }
    return false;
  }

  int pending = wpa_ctrl_pending(event_ctrl_);
  if (pending < 0) {
    if (fatal_error) {
      *fatal_error = true;
    }
    return false;
  }
  if (pending == 0) {
    return false;
  }

  std::vector<char> buf(kMaxWpaReplyBytes, '\0');
  size_t len = buf.size() - 1;
  int ret = wpa_ctrl_recv(event_ctrl_, buf.data(), &len);
  if (ret < 0) {
    if (errno != EAGAIN && errno != EWOULDBLOCK && fatal_error) {
      *fatal_error = true;
    }
    return false;
  }

  if (event_out) {
    event_out->assign(buf.data(), len);
  }
  return true;
}

std::unique_ptr<WpaCtrlChannelFactory> CreateDefaultWpaCtrlChannelFactory() {
  return std::make_unique<DefaultWpaCtrlChannelFactory>();
}

}  // namespace wifi_p2p
}  // namespace net
}  // namespace base
}  // namespace ave
