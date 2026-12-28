/*
 * curl_http_connection.cc
 * Copyright (C) 2024 youfa <vsyfar@gmail.com>
 *
 * Distributed under terms of the GPLv2 license.
 */

#include "base/net/http/curl_http_connection.h"

#include <strings.h>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <limits>
#include <string_view>
#include <utility>

namespace ave::base::net {
namespace {

constexpr off64_t kBlockSize = 256 * 1024;
constexpr std::string_view kContentRange = "Content-Range:";

struct Transfer {
  off64_t offset = 0;
  std::vector<char>& data;
  const HTTPConnection::StreamSink* sink = nullptr;
  int status = 0;
  off64_t start = -1;
  off64_t end = -1;
  off64_t length = -1;
  off64_t skip = 0;
  bool limit_reached = false;
};

template <typename T>
bool ParseNumber(std::string_view& text, T& number) {
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), number);
  if (error != std::errc{}) {
    return false;
  }
  text.remove_prefix(end - text.data());
  return true;
}

void ParseContentRange(std::string_view value, Transfer& transfer) {
  const auto start = value.find_first_not_of(" \t");
  if (start == std::string_view::npos) {
    return;
  }
  value.remove_prefix(start);
  if (!value.starts_with("bytes ")) {
    return;
  }
  value.remove_prefix(6);
  if (value.starts_with("*/")) {
    value.remove_prefix(2);
  } else {
    if (!ParseNumber(value, transfer.start) || !value.starts_with('-')) {
      return;
    }
    value.remove_prefix(1);
    if (!ParseNumber(value, transfer.end) || !value.starts_with('/')) {
      transfer.end = -1;
      return;
    }
    value.remove_prefix(1);
  }
  ParseNumber(value, transfer.length);
}

}  // namespace

CurlHttpConnection::CurlHttpConnection() : curl_(curl_easy_init()) {}

CurlHttpConnection::~CurlHttpConnection() {
  if (curl_) {
    curl_easy_cleanup(curl_);
  }
}

bool CurlHttpConnection::Connect(
    const char* uri,
    const std::unordered_map<std::string, std::string>& headers) {
  if (!ConnectForRead(uri, headers)) {
    return false;
  }
  connected_ = FetchBlock(0);
  return connected_;
}
bool CurlHttpConnection::ConnectForRead(
    const char* uri,
    const std::unordered_map<std::string, std::string>& headers) {
  if (!curl_ || !uri) {
    return false;
  }

  Disconnect();
  uri_ = uri;
  request_headers_ = headers;
  connected_ = true;
  return connected_;
}

void CurlHttpConnection::Disconnect() {
  if (curl_) {
    curl_easy_reset(curl_);
  }
  uri_.clear();
  mime_type_.clear();
  request_headers_.clear();
  content_length_ = -1;
  connected_ = false;
  cache_ = {};
}

status_t CurlHttpConnection::Stream(
    const char* uri,
    const std::unordered_map<std::string, std::string>& headers,
    const StreamSink& sink) {
  if (!curl_ || !uri || !sink) {
    return BAD_VALUE;
  }
  Disconnect();
  uri_ = uri;
  request_headers_ = headers;
  const bool ok = FetchBlock(0, &sink);
  Disconnect();
  return ok ? status_t{OK} : failure_;
}
bool CurlHttpConnection::FetchBlock(off64_t offset, const StreamSink* sink) {
  failure_ = UNKNOWN_ERROR;
  if (cancelled_.load()) {
    return false;
  }
  Block& block = cache_.back();
  block.offset = -1;
  block.data.clear();
  if (!sink) {
    block.data.reserve(kBlockSize);
  }
  Transfer transfer{.offset = offset, .data = block.data, .sink = sink};
  const off64_t end =
      offset +
      std::min(kBlockSize - 1, std::numeric_limits<off64_t>::max() - offset);
  const std::string range = std::to_string(offset) + "-" + std::to_string(end);

  curl_slist* headers = nullptr;
  for (const auto& [key, value] : request_headers_) {
    // The connection owns the Range header used to fill its cache.
    if (strcasecmp(key.c_str(), "Range") == 0 ||
        strcasecmp(key.c_str(), "Accept-Encoding") == 0) {
      continue;
    }
    const std::string header = key + ": " + value;
    curl_slist* next = curl_slist_append(headers, header.c_str());
    if (!next) {
      curl_slist_free_all(headers);
      return false;
    }
    headers = next;
  }

  curl_easy_setopt(curl_, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl_, CURLOPT_XFERINFODATA, this);
  curl_easy_setopt(
      curl_, CURLOPT_XFERINFOFUNCTION,
      +[](void* context, curl_off_t, curl_off_t, curl_off_t,
          curl_off_t) -> int {
        return static_cast<CurlHttpConnection*>(context)->cancelled_.load() ? 1
                                                                            : 0;
      });
  curl_easy_setopt(curl_, CURLOPT_URL, uri_.c_str());
  curl_easy_setopt(curl_, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(curl_, CURLOPT_LOW_SPEED_LIMIT, 1L);
  curl_easy_setopt(curl_, CURLOPT_LOW_SPEED_TIME, 10L);
  if (!sink) {
    curl_easy_setopt(curl_, CURLOPT_RANGE, range.c_str());
  }
  curl_easy_setopt(curl_, CURLOPT_ACCEPT_ENCODING, "identity");
  curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl_, CURLOPT_HEADERFUNCTION, HeaderCallback);
  curl_easy_setopt(curl_, CURLOPT_HEADERDATA, &transfer);
  curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, WriteCallback);
  curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &transfer);
  const CURLcode result = curl_easy_perform(curl_);
  curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, nullptr);
  curl_slist_free_all(headers);

  if (result == CURLE_OPERATION_TIMEDOUT) {
    failure_ = TIMED_OUT;
  } else if (transfer.status >= 500 || transfer.status == 408 ||
             transfer.status == 429 || result == CURLE_COULDNT_CONNECT ||
             result == CURLE_COULDNT_RESOLVE_HOST ||
             result == CURLE_RECV_ERROR || result == CURLE_SEND_ERROR ||
             result == CURLE_PARTIAL_FILE || result == CURLE_GOT_NOTHING) {
    failure_ = -EIO;
  }
  if (sink) {
    return result == CURLE_OK && transfer.status == 200;
  }
  if (result != CURLE_OK &&
      (result != CURLE_WRITE_ERROR || !transfer.limit_reached)) {
    return false;
  }

  if (transfer.status == 206) {
    if (transfer.start != offset || transfer.end < offset ||
        transfer.end > end ||
        !std::cmp_equal(block.data.size(), transfer.end - offset + 1) ||
        (transfer.length >= 0 && transfer.end >= transfer.length)) {
      return false;
    }
    if (transfer.length >= 0) {
      content_length_ = transfer.length;
    }
  } else if (transfer.status == 200) {
    curl_off_t length = -1;
    if (curl_easy_getinfo(curl_, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length) ==
            CURLE_OK &&
        length >= 0) {
      content_length_ = length;
    } else if (!transfer.limit_reached) {
      content_length_ =
          offset - transfer.skip + static_cast<off64_t>(block.data.size());
    }
  } else if (transfer.status == 416 && transfer.length >= 0 &&
             offset >= transfer.length) {
    content_length_ = transfer.length;
  } else {
    return false;
  }

  if (offset == 0) {
    char* content_type = nullptr;
    curl_easy_getinfo(curl_, CURLINFO_CONTENT_TYPE, &content_type);
    if (content_type) {
      mime_type_ = content_type;
    }
  }
  block.offset = offset;
  std::swap(cache_.front(), cache_.back());
  return true;
}

ssize_t CurlHttpConnection::ReadAt(off64_t offset, void* data, size_t size) {
  if (!connected_ || offset < 0) {
    return -1;
  }
  if (size == 0 || (content_length_ >= 0 && offset >= content_length_)) {
    return 0;
  }

  const auto contains_offset = [offset](const Block& block) {
    return block.offset >= 0 && offset >= block.offset &&
           std::cmp_less(offset - block.offset, block.data.size());
  };
  if (!contains_offset(cache_.front())) {
    if (contains_offset(cache_.back())) {
      std::swap(cache_.front(), cache_.back());
    } else if (!FetchBlock(offset)) {
      return failure_;
    }
  }

  const auto& block = cache_.front();
  if (block.data.empty()) {
    return 0;
  }
  const auto& bytes = block.data;
  const auto index = static_cast<size_t>(offset - block.offset);
  const size_t count = std::min(size, bytes.size() - index);
  memcpy(data, bytes.data() + index, count);
  return static_cast<ssize_t>(count);
}

off64_t CurlHttpConnection::GetSize() {
  return content_length_;
}

status_t CurlHttpConnection::GetMIMEType(std::string& mime_type) {
  if (!connected_) {
    return -1;
  }
  mime_type = mime_type_;
  return 0;
}

status_t CurlHttpConnection::GetUri(std::string& uri) {
  if (!connected_) {
    return -1;
  }
  uri = uri_;
  return 0;
}

size_t CurlHttpConnection::HeaderCallback(char* buffer,
                                          size_t size,
                                          size_t nitems,
                                          void* userdata) {
  const size_t length = size * nitems;
  std::string_view line(buffer, length);
  auto& transfer = *static_cast<Transfer*>(userdata);
  if (line.starts_with("HTTP/")) {
    const auto space = line.find(' ');
    if (space != std::string_view::npos) {
      line.remove_prefix(space + 1);
      transfer.status = 0;
      ParseNumber(line, transfer.status);
      transfer.start = transfer.end = transfer.length = -1;
      transfer.skip = transfer.status == 200 ? transfer.offset : 0;
      transfer.data.clear();
    }
  } else if (line.size() >= kContentRange.size() &&
             strncasecmp(line.data(), kContentRange.data(),
                         kContentRange.size()) == 0) {
    ParseContentRange(line.substr(kContentRange.size()), transfer);
  }
  return length;
}

size_t CurlHttpConnection::WriteCallback(char* ptr,
                                         size_t size,
                                         size_t nmemb,
                                         void* userdata) {
  const size_t length = size * nmemb;
  auto& transfer = *static_cast<Transfer*>(userdata);
  if (transfer.status != 200 && transfer.status != 206) {
    return length;
  }
  if (transfer.sink) {
    return transfer.status == 200 &&
                   (*transfer.sink)(
                       {reinterpret_cast<const uint8_t*>(ptr), length})
               ? length
               : 0;
  }
  const off64_t skipped = std::min(transfer.skip, static_cast<off64_t>(length));
  transfer.skip -= skipped;
  const auto skip = static_cast<size_t>(skipped);
  const size_t available = length - skip;
  const size_t room = kBlockSize - transfer.data.size();
  if (transfer.status == 206 && available > room) {
    return 0;
  }
  const size_t count = std::min(room, available);
  transfer.data.insert(transfer.data.end(), ptr + skip, ptr + skip + count);
  if (transfer.status == 200 && transfer.data.size() == kBlockSize) {
    // A server ignored Range. Stop once this block has been collected.
    transfer.limit_reached = true;
    return 0;
  }
  return length;
}

}  // namespace ave::base::net
