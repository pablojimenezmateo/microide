#pragma once

#include <sys/mman.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <new>
#include <vector>

#include "util/HeapUsage.h"

namespace microide::util {

class LargeBlockPool {
 public:
  static constexpr std::size_t kMinBlockBytes = 256u * 1024;
  static constexpr std::size_t kMaxKeptBlockBytes = 32u * 1024 * 1024;
  static constexpr std::size_t kSizeClassesPerDoubling = 8;

  struct Stats {
    std::uint64_t mapped_blocks = 0;
    std::uint64_t reused_blocks = 0;
    std::uint64_t unmapped_blocks = 0;
    std::uint64_t kept_blocks = 0;
    std::uint64_t kept_bytes = 0;
  };

  LargeBlockPool() = default;
  ~LargeBlockPool() { (void)ReleaseKeptBlocks(); }
  LargeBlockPool(const LargeBlockPool&) = delete;
  LargeBlockPool& operator=(const LargeBlockPool&) = delete;

  static LargeBlockPool& Process() {
    static LargeBlockPool& pool = *new LargeBlockPool();
    return pool;
  }

  static constexpr bool Serves(std::size_t bytes) {
    return MICROIDE_GLIBC_MALLOC_IS_THE_ALLOCATOR != 0 && bytes >= kMinBlockBytes;
  }

  static constexpr std::size_t BlockBytesFor(std::size_t bytes) {
    const std::size_t step = std::bit_floor(bytes) / kSizeClassesPerDoubling;
    return (bytes + step - 1) / step * step;
  }

  [[nodiscard]] void* Acquire(std::size_t bytes) {
    const std::size_t block_bytes = BlockBytesFor(bytes);
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      for (std::size_t index = kept_.size(); index-- > 0;) {
        if (kept_[index].block_bytes == block_bytes) {
          void* block = kept_[index].block;
          kept_[index] = kept_.back();
          kept_.pop_back();
          ++stats_.reused_blocks;
          --stats_.kept_blocks;
          stats_.kept_bytes -= block_bytes;
          return block;
        }
      }
      ++stats_.mapped_blocks;
    }
    void* block = ::mmap(nullptr, block_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (block == MAP_FAILED) {
      throw std::bad_alloc();
    }
    return block;
  }

  void Release(void* block, std::size_t bytes) noexcept {
    const std::size_t block_bytes = BlockBytesFor(bytes);
    if (block_bytes <= kMaxKeptBlockBytes) {
      const std::lock_guard<std::mutex> lock(mutex_);
      kept_.push_back(KeptBlock{.block = block, .block_bytes = block_bytes});
      ++stats_.kept_blocks;
      stats_.kept_bytes += block_bytes;
      return;
    }
    Unmap(block, block_bytes);
    const std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.unmapped_blocks;
  }

  std::uint64_t ReleaseKeptBlocks() noexcept {
    std::vector<KeptBlock> released;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      released.swap(kept_);
      stats_.unmapped_blocks += released.size();
      stats_.kept_blocks = 0;
      stats_.kept_bytes = 0;
    }
    std::uint64_t bytes = 0;
    for (const KeptBlock& kept : released) {
      Unmap(kept.block, kept.block_bytes);
      bytes += kept.block_bytes;
    }
    return bytes;
  }

  Stats stats() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
  }

 private:
  struct KeptBlock {
    void* block = nullptr;
    std::size_t block_bytes = 0;
  };

  static void Unmap(void* block, std::size_t block_bytes) noexcept {
    (void)::madvise(block, block_bytes, MADV_DONTNEED);
    (void)::munmap(block, block_bytes);
  }

  mutable std::mutex mutex_;
  std::vector<KeptBlock> kept_;
  Stats stats_;
};

template <typename T>
class LargeBlockAllocator {
 public:
  using value_type = T;

  LargeBlockAllocator() noexcept = default;
  template <typename U>
  LargeBlockAllocator(const LargeBlockAllocator<U>&) noexcept {}  // NOLINT(google-explicit-constructor): allocator rebind

  [[nodiscard]] T* allocate(std::size_t count) {
    static_assert(alignof(T) <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);
    if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
      throw std::bad_array_new_length();
    }
    const std::size_t bytes = count * sizeof(T);
    return static_cast<T*>(LargeBlockPool::Serves(bytes) ? LargeBlockPool::Process().Acquire(bytes)
                                                         : ::operator new(bytes));
  }

  void deallocate(T* block, std::size_t count) noexcept {
    const std::size_t bytes = count * sizeof(T);
    if (LargeBlockPool::Serves(bytes)) {
      LargeBlockPool::Process().Release(block, bytes);
    } else {
      ::operator delete(block, bytes);
    }
  }

  template <typename U>
  bool operator==(const LargeBlockAllocator<U>&) const noexcept {
    return true;
  }
};

template <typename T>
using LargeVector = std::vector<T, LargeBlockAllocator<T>>;

}
