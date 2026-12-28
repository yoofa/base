#include "base/data_source/cached_data_source.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace ave::base {
namespace {

constexpr off64_t kBlockSize = 256 * 1024;
constexpr off64_t kLowWater = 1024 * 1024;
constexpr off64_t kHighWater = 4 * 1024 * 1024;
constexpr size_t kMaxBlocks = 8 * 1024 * 1024 / kBlockSize;

off64_t AddOffset(off64_t offset, off64_t delta) {
  return offset + std::min(delta, std::numeric_limits<off64_t>::max() - offset);
}

}  // namespace

CachedDataSource::CachedDataSource(std::shared_ptr<DataSource> source)
    : source_(std::move(source)) {}

CachedDataSource::~CachedDataSource() {
  Close();
}

status_t CachedDataSource::InitCheck() const {
  std::scoped_lock lock(source_mutex_);
  return source_->InitCheck();
}

status_t CachedDataSource::GetSize(off64_t* size) {
  std::scoped_lock lock(source_mutex_);
  return source_->GetSize(size);
}

int32_t CachedDataSource::Flags() {
  std::scoped_lock lock(source_mutex_);
  return source_->Flags() | kIsCachingDataSource | kSeekable;
}

std::string CachedDataSource::GetUri() {
  std::scoped_lock lock(source_mutex_);
  return source_->GetUri();
}

std::string CachedDataSource::GetMimeType() {
  std::scoped_lock lock(source_mutex_);
  return source_->GetMimeType();
}

void CachedDataSource::Close() {
  {
    std::scoped_lock lock(mutex_);
    if (closed_) {
      return;
    }
    closed_ = true;
    changed_.notify_all();
  }
  if (worker_.joinable()) {
    worker_.join();
  }
  std::scoped_lock lock(source_mutex_);
  source_->Close();
}

std::list<CachedDataSource::Block>::iterator CachedDataSource::FindBlockLocked(
    off64_t offset) {
  return std::ranges::find_if(blocks_, [offset](const Block& block) {
    return block.offset <= offset &&
           std::cmp_less(offset - block.offset, block.bytes.size());
  });
}

void CachedDataSource::ExtendPrefetchLocked() {
  if (prefetch_end_ <= AddOffset(read_end_, kLowWater)) {
    prefetch_end_ = AddOffset(read_end_, kHighWater);
  }
}

ssize_t CachedDataSource::Read(void* data, size_t size) {
  std::scoped_lock reader(read_mutex_);
  const ssize_t count = ReadAtLocked(position_, data, size);
  if (count > 0) {
    position_ += count;
  }
  return count;
}

ssize_t CachedDataSource::Seek(off64_t offset, int whence) {
  std::scoped_lock reader(read_mutex_);
  off64_t origin = 0;
  switch (whence) {
    case SEEK_SET:
      break;
    case SEEK_CUR:
      origin = position_;
      break;
    case SEEK_END: {
      const status_t status = GetSize(&origin);
      if (status != OK) {
        return status;
      }
      break;
    }
    default:
      return BAD_VALUE;
  }

  if (origin < 0 || offset < -origin ||
      offset > std::numeric_limits<off64_t>::max() - origin) {
    return BAD_VALUE;
  }
  const off64_t position = origin + offset;
  if (!std::in_range<ssize_t>(position)) {
    return BAD_VALUE;
  }
  position_ = position;
  return static_cast<ssize_t>(position);
}

status_t CachedDataSource::GetPosition(off64_t* position) {
  if (!position) {
    return BAD_VALUE;
  }
  std::scoped_lock reader(read_mutex_);
  *position = position_;
  return OK;
}

ssize_t CachedDataSource::ReadAt(off64_t offset, void* data, size_t size) {
  std::scoped_lock reader(read_mutex_);
  return ReadAtLocked(offset, data, size);
}

ssize_t CachedDataSource::ReadAtLocked(off64_t offset,
                                       void* data,
                                       size_t size) {
  if (offset < 0 ||
      std::cmp_greater(size, std::numeric_limits<off64_t>::max() - offset) ||
      size > static_cast<size_t>(std::numeric_limits<ssize_t>::max())) {
    return BAD_VALUE;
  }
  if (size == 0) {
    return 0;
  }

  std::unique_lock lock(mutex_);
  if (!closed_ && !worker_.joinable()) {
    worker_ = std::thread(&CachedDataSource::Run, this);
  }
  size_t copied = 0;
  while (!closed_ && copied < size) {
    if (eof_offset_ && offset >= *eof_offset_) {
      break;
    }

    auto block = FindBlockLocked(offset);
    if (block != blocks_.end()) {
      const auto index = static_cast<size_t>(offset - block->offset);
      const size_t count = std::min(size - copied, block->bytes.size() - index);
      memcpy(static_cast<uint8_t*>(data) + copied, block->bytes.data() + index,
             count);
      copied += count;
      offset += static_cast<off64_t>(count);
      blocks_.splice(blocks_.begin(), blocks_, block);
      if (offset >= read_end_ && offset <= fetch_offset_) {
        read_end_ = offset;
        ExtendPrefetchLocked();
        changed_.notify_all();
      }
      continue;
    }

    const off64_t block_start = offset - offset % kBlockSize;
    const bool fetch_covers_offset =
        fetch_offset_ <= offset && offset - fetch_offset_ < kBlockSize;
    if (fetch_error_ || !fetch_covers_offset ||
        fetch_offset_ >= prefetch_end_) {
      // Prioritize the missing block and keep nearby cached blocks.
      fetch_offset_ = block_start;
      read_end_ = block_start;
      prefetch_end_ = AddOffset(block_start, kHighWater);
      fetch_error_.reset();
      ++generation_;
    }
    requested_offset_ = offset;
    changed_.notify_all();
    changed_.wait(lock, [this, offset] {
      return closed_ || fetch_error_ ||
             (eof_offset_ && offset >= *eof_offset_) ||
             FindBlockLocked(offset) != blocks_.end();
    });
    requested_offset_.reset();
    if (!closed_ && fetch_error_ && FindBlockLocked(offset) == blocks_.end()) {
      return *fetch_error_;
    }
  }
  return closed_ ? static_cast<ssize_t>(INVALID_OPERATION)
                 : static_cast<ssize_t>(copied);
}

void CachedDataSource::SetPrefetchEnabled(bool enabled) {
  std::scoped_lock lock(mutex_);
  prefetch_enabled_ = enabled;
  changed_.notify_all();
}

void CachedDataSource::Run() {
  std::unique_lock lock(mutex_);
  for (;;) {
    changed_.wait(lock, [this] {
      const bool requested =
          requested_offset_ && fetch_offset_ <= *requested_offset_;
      return closed_ || ((prefetch_enabled_ || requested) && !fetch_error_ &&
                         fetch_offset_ < prefetch_end_ &&
                         (!eof_offset_ || fetch_offset_ < *eof_offset_));
    });
    if (closed_) {
      return;
    }

    auto cached = FindBlockLocked(fetch_offset_);
    if (cached != blocks_.end()) {
      fetch_offset_ =
          cached->offset + static_cast<off64_t>(cached->bytes.size());
      blocks_.splice(blocks_.begin(), blocks_, cached);
      continue;
    }

    const off64_t offset = fetch_offset_;
    const uint64_t generation = generation_;
    const auto length =
        static_cast<size_t>(AddOffset(offset, kBlockSize) - offset);
    lock.unlock();
    Block block{.offset = offset, .bytes = std::vector<uint8_t>(length)};
    ssize_t count{};
    {
      std::scoped_lock source_lock(source_mutex_);
      count = source_->ReadAt(offset, block.bytes.data(), block.bytes.size());
    }
    lock.lock();

    if (closed_ || generation != generation_) {
      // A seek or close superseded this upstream read.
      continue;
    }
    if (count < 0) {
      fetch_error_ = count;
    } else if (count == 0) {
      // A far seek can hit EOF beyond the real resource end.
      eof_offset_ = std::min(eof_offset_.value_or(offset), offset);
    } else {
      block.bytes.resize(static_cast<size_t>(count));
      fetch_offset_ = offset + count;
      blocks_.push_front(std::move(block));
      if (blocks_.size() > kMaxBlocks) {
        blocks_.pop_back();
      }
    }
    changed_.notify_all();
  }
}

}  // namespace ave::base
