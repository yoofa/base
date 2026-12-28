#ifndef BASE_NET_HTTP_HTTP_REQUEST_GROUP_H_
#define BASE_NET_HTTP_HTTP_REQUEST_GROUP_H_

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>
#include "base/net/http/http_provider.h"

namespace ave::base::net {

// A single owner's connections to a potentially shared transport. Cancelling
// the group also rejects late requests from workers that have not exited yet.
class HttpRequestGroup final : public HTTPProvider {
 public:
  explicit HttpRequestGroup(std::shared_ptr<HTTPProvider> provider)
      : provider_(std::move(provider)) {}

  bool SupportsScheme(const std::string& scheme) override {
    return provider_ && provider_->SupportsScheme(scheme);
  }

  std::shared_ptr<HTTPConnection> CreateConnection() override {
    auto connection = provider_ ? provider_->CreateConnection() : nullptr;
    std::scoped_lock lock(mutex_);
    if (cancelled_ || !connection) {
      return nullptr;
    }
    std::erase_if(active_, [](const auto& entry) { return entry.expired(); });
    active_.push_back(connection);
    return connection;
  }

  bool Cancelled() {
    std::scoped_lock lock(mutex_);
    return cancelled_;
  }

  void Cancel() {
    std::vector<std::weak_ptr<HTTPConnection>> pending;
    {
      std::scoped_lock lock(mutex_);
      cancelled_ = true;
      pending.swap(active_);
    }
    for (const auto& entry : pending) {
      if (auto connection = entry.lock()) {
        connection->Cancel();
      }
    }
  }

 private:
  const std::shared_ptr<HTTPProvider> provider_;
  std::mutex mutex_;
  bool cancelled_ = false;
  std::vector<std::weak_ptr<HTTPConnection>> active_;
};
}  // namespace ave::base::net
#endif
