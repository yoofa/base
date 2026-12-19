#include "base/data_source/http_source.h"

#include <gtest/gtest.h>
#include <string_view>

#include "base/net/http/http_request_group.h"

namespace ave::base {
namespace {

class TestHttpConnection : public net::HTTPConnection {
 public:
  bool Connect(
      const char* uri,
      const std::unordered_map<std::string, std::string>& headers) override {
    ++connect_count;
    return can_connect && std::string_view(uri) == "http://localhost/video" &&
           headers.contains("User-Agent");
  }
  void Cancel() override { ++cancellations; }
  int cancellations = 0;
  void Disconnect() override {}
  ssize_t ReadAt(off64_t offset, void* data, size_t size) override {
    if (offset != 0 || size == 0) {
      return 0;
    }
    *static_cast<char*>(data) = 'x';
    return 1;
  }
  off64_t GetSize() override { return 1; }
  status_t GetMIMEType(std::string&) override { return UNKNOWN_ERROR; }
  status_t GetUri(std::string&) override { return UNKNOWN_ERROR; }

  int connect_count = 0;
  bool can_connect = true;
};

TEST(HttpSourceTest, CancellationIsTerminalAndScopedToOneOwner) {
  class Provider final : public net::HTTPProvider {
   public:
    std::shared_ptr<net::HTTPConnection> CreateConnection() override {
      return std::make_shared<TestHttpConnection>();
    }
    bool SupportsScheme(const std::string&) override { return true; }
  };
  auto transport = std::make_shared<Provider>();
  net::HttpRequestGroup first(transport);
  net::HttpRequestGroup second(transport);
  auto a =
      std::static_pointer_cast<TestHttpConnection>(first.CreateConnection());
  auto b =
      std::static_pointer_cast<TestHttpConnection>(second.CreateConnection());
  first.Cancel();
  first.Cancel();
  EXPECT_EQ(a->cancellations, 1);
  EXPECT_EQ(b->cancellations, 0);
  EXPECT_FALSE(first.CreateConnection());
  EXPECT_TRUE(second.CreateConnection());
}

TEST(HttpSourceTest, ConnectsOnDemandAndReusesConnection) {
  auto connection = std::make_shared<TestHttpConnection>();
  HTTPSource source(connection, "http://localhost/video", {});
  EXPECT_EQ(source.InitCheck(), OK);
  EXPECT_EQ(connection->connect_count, 0);

  off64_t size = -1;
  EXPECT_EQ(source.GetSize(&size), OK);
  EXPECT_EQ(size, 1);
  char byte = 0;
  EXPECT_EQ(source.ReadAt(0, &byte, 1), 1);
  EXPECT_EQ(byte, 'x');
  EXPECT_EQ(connection->connect_count, 1);
}

TEST(HttpSourceTest, ReportsDeferredConnectionFailure) {
  auto connection = std::make_shared<TestHttpConnection>();
  connection->can_connect = false;
  HTTPSource source(connection, "http://localhost/video", {});

  char byte = 0;
  EXPECT_EQ(source.ReadAt(0, &byte, 1), UNKNOWN_ERROR);
  off64_t size = -1;
  EXPECT_EQ(source.GetSize(&size), UNKNOWN_ERROR);
  EXPECT_EQ(connection->connect_count, 1);
}

}  // namespace
}  // namespace ave::base
