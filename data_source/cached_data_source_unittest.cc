#include "base/data_source/cached_data_source.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <future>
#include <limits>
#include <set>

namespace ave::base {
namespace {

using namespace std::chrono_literals;

constexpr off64_t kBlock = 256 * 1024;
constexpr off64_t kFileSize = 32 * 1024 * 1024 + 3;

class TestSource final : public DataSource {
 public:
  explicit TestSource(off64_t blocked_offset = -1)
      : blocked_offset_(blocked_offset) {}

  status_t InitCheck() const override { return OK; }

  status_t GetSize(off64_t* size) override {
    *size = kFileSize;
    return OK;
  }

  ssize_t ReadAt(off64_t offset, void* out, size_t size) override {
    std::unique_lock lock(mutex_);
    requests_.insert(offset);
    changed_.notify_all();
    if (offset == blocked_offset_) {
      changed_.wait(lock, [this] { return released_; });
    }
    if (offset >= kFileSize) {
      return 0;
    }
    const auto count = std::min(size, static_cast<size_t>(kFileSize - offset));
    std::fill_n(static_cast<uint8_t*>(out), count,
                static_cast<uint8_t>(offset / kBlock));
    return static_cast<ssize_t>(count);
  }

  bool WaitForRequest(off64_t offset, std::chrono::milliseconds timeout = 2s) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, timeout,
                             [&] { return requests_.contains(offset); });
  }

  void Unblock() {
    std::scoped_lock lock(mutex_);
    released_ = true;
    changed_.notify_all();
  }

 private:
  const off64_t blocked_offset_;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::set<off64_t> requests_;
  bool released_ = false;
};

TEST(CachedDataSourceTest, DisablingPrefetchStillServesExplicitReads) {
  auto source = std::make_shared<TestSource>();
  CachedDataSource cache(source);
  cache.SetPrefetchEnabled(false);
  uint8_t byte = 0;
  ASSERT_EQ(cache.ReadAt(0, &byte, 1), 1);
  ASSERT_EQ(cache.ReadAt(2 * kBlock, &byte, 1), 1);
  EXPECT_EQ(byte, 2);
  EXPECT_FALSE(source->WaitForRequest(3 * kBlock, 100ms));
  cache.SetPrefetchEnabled(true);
  EXPECT_TRUE(source->WaitForRequest(3 * kBlock));
}

TEST(CachedDataSourceTest, PrefetchesAndReadsAcrossBlocks) {
  auto source = std::make_shared<TestSource>();
  CachedDataSource cache(source);
  uint8_t byte = 0xff;
  ASSERT_EQ(cache.ReadAt(0, &byte, 1), 1);
  EXPECT_EQ(byte, 0);
  ASSERT_TRUE(source->WaitForRequest(2 * kBlock));

  std::array<uint8_t, 2> bytes{};
  EXPECT_EQ(cache.ReadAt(kBlock - 1, bytes.data(), bytes.size()), 2);
  EXPECT_EQ(bytes[0], 0);
  EXPECT_EQ(bytes[1], 1);
  EXPECT_EQ(cache.ReadAt(kBlock, &byte, 1), 1);
  EXPECT_EQ(byte, 1);
}

TEST(CachedDataSourceTest, SeeksOutsideCacheAndReturnsShortReadAtEof) {
  CachedDataSource cache(std::make_shared<TestSource>());
  std::array<uint8_t, 8> bytes{};
  ASSERT_EQ(cache.ReadAt(0, bytes.data(), bytes.size()), 8);
  EXPECT_EQ(cache.ReadAt(kFileSize - 3, bytes.data(), bytes.size()), 3);
  EXPECT_EQ(bytes[0], static_cast<uint8_t>(kFileSize / kBlock));
  EXPECT_EQ(cache.ReadAt(kFileSize, bytes.data(), bytes.size()), 0);
  EXPECT_EQ(cache.ReadAt(0, bytes.data(), bytes.size()), 8);
}

TEST(CachedDataSourceTest, SequentialReadAndSeekUseAnIndependentPosition) {
  CachedDataSource cache(std::make_shared<TestSource>());
  EXPECT_TRUE(cache.Flags() & DataSource::kSeekable);
  std::array<uint8_t, 4> bytes{};
  ASSERT_EQ(cache.Seek(kBlock - 1, SEEK_SET), kBlock - 1);
  ASSERT_EQ(cache.ReadAt(0, bytes.data(), bytes.size()), 4);
  ASSERT_EQ(cache.Read(bytes.data(), bytes.size()), 4);
  EXPECT_EQ(bytes[0], 0);
  EXPECT_EQ(bytes[1], 1);
  EXPECT_EQ(cache.Seek(-2, SEEK_CUR), kBlock + 1);

  ASSERT_EQ(cache.Seek(-3, SEEK_END), kFileSize - 3);
  ASSERT_EQ(cache.Read(bytes.data(), bytes.size()), 3);
  EXPECT_EQ(cache.Read(bytes.data(), bytes.size()), 0);
  EXPECT_EQ(cache.Seek(std::numeric_limits<off64_t>::max(), SEEK_CUR),
            BAD_VALUE);
  EXPECT_EQ(cache.Seek(-1, SEEK_SET), BAD_VALUE);
  off64_t position = -1;
  EXPECT_EQ(cache.GetPosition(&position), OK);
  EXPECT_EQ(position, kFileSize);
}

TEST(CachedDataSourceTest, ReadingNearLowWaterResumesPrefetch) {
  auto source = std::make_shared<TestSource>();
  CachedDataSource cache(source);
  uint8_t byte = 0;
  ASSERT_EQ(cache.ReadAt(0, &byte, 1), 1);
  ASSERT_TRUE(source->WaitForRequest(4 * 1024 * 1024 - kBlock));
  ASSERT_EQ(cache.ReadAt(3 * 1024 * 1024, &byte, 1), 1);
  EXPECT_TRUE(source->WaitForRequest(4 * 1024 * 1024));
}

TEST(CachedDataSourceTest, ClosingWakesReaderDuringAnUpstreamRead) {
  auto source = std::make_shared<TestSource>(0);
  CachedDataSource cache(source);
  auto read = std::async(std::launch::async, [&] {
    uint8_t byte = 0;
    return cache.ReadAt(0, &byte, 1);
  });
  if (!source->WaitForRequest(0)) {
    source->Unblock();
    FAIL() << "Upstream read never started";
  }
  auto close = std::async(std::launch::async, [&] { cache.Close(); });
  EXPECT_EQ(read.wait_for(2s), std::future_status::ready);
  source->Unblock();
  EXPECT_EQ(read.get(), INVALID_OPERATION);
  close.get();
}

}  // namespace
}  // namespace ave::base
