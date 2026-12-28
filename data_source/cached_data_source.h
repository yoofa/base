#ifndef AVE_BASE_DATA_SOURCE_CACHED_DATA_SOURCE_H_
#define AVE_BASE_DATA_SOURCE_CACHED_DATA_SOURCE_H_

#include <condition_variable>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "base/data_source/data_source.h"

namespace ave::base {

// Adds bounded background read-ahead and a sequential cursor to a
// random-access data source. ReadAt does not move the cursor.
class CachedDataSource final : public DataSource {
 public:
  explicit CachedDataSource(std::shared_ptr<DataSource> source);
  ~CachedDataSource() override;

  status_t InitCheck() const override;
  ssize_t Read(void* data, size_t size) override;
  ssize_t ReadAt(off64_t offset, void* data, size_t size) override;
  ssize_t Seek(off64_t offset, int whence) override;
  status_t GetPosition(off64_t* position) override;
  status_t GetSize(off64_t* size) override;
  int32_t Flags() override;
  std::string GetUri() override;
  std::string GetMimeType() override;
  void Close() override;
  void SetPrefetchEnabled(bool enabled) override;

 private:
  struct Block {
    off64_t offset;
    std::vector<uint8_t> bytes;
  };

  std::list<Block>::iterator FindBlockLocked(off64_t offset);
  ssize_t ReadAtLocked(off64_t offset, void* data, size_t size);
  void ExtendPrefetchLocked();
  void Run();

  const std::shared_ptr<DataSource> source_;
  mutable std::mutex source_mutex_;
  std::mutex read_mutex_;
  off64_t position_ = 0;  // Guarded by read_mutex_.
  std::mutex mutex_;
  std::condition_variable changed_;
  std::list<Block> blocks_;
  off64_t read_end_ = 0;
  off64_t fetch_offset_ = 0;
  off64_t prefetch_end_ = 0;
  std::optional<off64_t> eof_offset_;
  std::optional<ssize_t> fetch_error_;
  uint64_t generation_ = 0;
  // read_mutex_ serializes clients, so only one miss can be pending.
  std::optional<off64_t> requested_offset_;
  bool prefetch_enabled_ = true;
  bool closed_ = false;
  std::thread worker_;
};

}  // namespace ave::base

#endif  // AVE_BASE_DATA_SOURCE_CACHED_DATA_SOURCE_H_
