/*
 * http_connection.h
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef HTTP_CONNECTION_H
#define HTTP_CONNECTION_H

#include <functional>
#include <span>
#include <string>
#include <unordered_map>

#include "base/errors.h"

namespace ave {
namespace base {
namespace net {

class HTTPConnection {
 public:
  HTTPConnection() = default;
  virtual ~HTTPConnection() = default;
  virtual bool Connect(
      const char* uri,
      const std::unordered_map<std::string, std::string>& headers) = 0;

  // Random reads need no metadata probe. Providers may defer the first
  // transfer to ReadAt so retries do not download the file prefix.
  virtual bool ConnectForRead(
      const char* uri,
      const std::unordered_map<std::string, std::string>& headers) {
    return Connect(uri, headers);
  }

  // Synchronously deliver a single GET body in order. The span is valid
  // only during the callback. INVALID_OPERATION means no stream was opened.
  using StreamSink = std::function<bool(std::span<const uint8_t>)>;
  virtual status_t Stream(const char*,
                          const std::unordered_map<std::string, std::string>&,
                          const StreamSink&) {
    return INVALID_OPERATION;
  }
  // Terminal, nonblocking cancellation from any thread. The I/O thread
  // remains responsible for Disconnect and destruction.
  virtual void Cancel() {}
  virtual void Disconnect() = 0;
  virtual ssize_t ReadAt(off64_t offset, void* data, size_t size) = 0;
  virtual off64_t GetSize() = 0;
  virtual status_t GetMIMEType(std::string& mime_type) = 0;
  virtual status_t GetUri(std::string& uri) = 0;

  HTTPConnection(const HTTPConnection&) = delete;
  HTTPConnection& operator=(const HTTPConnection&) = delete;
};

}  // namespace net
}  // namespace base
}  // namespace ave

#endif /* !HTTP_CONNECTION_H */
