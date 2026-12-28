/*
 * curl_http_connection.h
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#ifndef CURL_HTTP_CONNECTION_H
#define CURL_HTTP_CONNECTION_H

#include <curl/curl.h>

#include <array>
#include <atomic>
#include <string>
#include <vector>

#include "base/net/http/http_connection.h"

namespace ave {
namespace base {
namespace net {

class CurlHttpConnection : public HTTPConnection {
 public:
  CurlHttpConnection();
  ~CurlHttpConnection() override;

  // HTTPConnection implementation
  bool ConnectForRead(
      const char* uri,
      const std::unordered_map<std::string, std::string>& headers) override;
  bool Connect(
      const char* uri,
      const std::unordered_map<std::string, std::string>& headers) override;
  status_t Stream(const char* uri,
                  const std::unordered_map<std::string, std::string>& headers,
                  const StreamSink& sink) override;
  void Cancel() override { cancelled_.store(true); }
  void Disconnect() override;
  ssize_t ReadAt(off64_t offset, void* data, size_t size) override;
  off64_t GetSize() override;
  status_t GetMIMEType(std::string& mime_type) override;
  status_t GetUri(std::string& uri) override;

 private:
  static size_t HeaderCallback(char* buffer,
                               size_t size,
                               size_t nitems,
                               void* userdata);
  static size_t WriteCallback(char* ptr,
                              size_t size,
                              size_t nmemb,
                              void* userdata);
  struct Block {
    off64_t offset = -1;
    std::vector<char> data;
  };

  bool FetchBlock(off64_t offset, const StreamSink* sink = nullptr);

  status_t failure_ = UNKNOWN_ERROR;
  CURL* curl_;
  std::atomic<bool> cancelled_{false};
  std::string uri_;
  std::string mime_type_;
  std::unordered_map<std::string, std::string> request_headers_;
  off64_t content_length_ = -1;
  bool connected_ = false;
  std::array<Block, 2> cache_;
};

}  // namespace net
}  // namespace base
}  // namespace ave

#endif /* !CURL_HTTP_CONNECTION_H */
