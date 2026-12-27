#include "TestSupport.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "util/LargeBlockPool.h"

namespace microide::tests {
namespace {

using util::LargeBlockPool;

constexpr std::size_t kSmallest = LargeBlockPool::kMinBlockBytes;

static_assert(LargeBlockPool::BlockBytesFor(kSmallest) == kSmallest);
static_assert(LargeBlockPool::BlockBytesFor(kSmallest + 1) == kSmallest + kSmallest / 8);
static_assert(LargeBlockPool::BlockBytesFor(3 * kSmallest) == 3 * kSmallest);
static_assert(LargeBlockPool::BlockBytesFor(3 * kSmallest + 1) == 3 * kSmallest + kSmallest / 4);
static_assert(LargeBlockPool::BlockBytesFor(kSmallest + 1) % 4096 == 0);

void TestAReleasedBlockServesTheNextRequestOfItsSizeClass() {
  LargeBlockPool pool;
  void* first = pool.Acquire(kSmallest + 100);
  std::memset(first, 0x5a, kSmallest + 100);
  pool.Release(first, kSmallest + 100);
  Expect(pool.stats().kept_blocks == 1 && pool.stats().kept_bytes == LargeBlockPool::BlockBytesFor(kSmallest + 100),
         "a released block is kept, counted at its size class");

  void* other_class = pool.Acquire(2 * kSmallest);
  Expect(other_class != first && pool.stats().mapped_blocks == 2 && pool.stats().kept_blocks == 1,
         "a request of another size class is mapped fresh and leaves the kept block alone");

  void* again = pool.Acquire(kSmallest + 5000);
  Expect(again == first, "a request in the kept block's size class gets that block back");
  const LargeBlockPool::Stats stats = pool.stats();
  Expect(stats.mapped_blocks == 2 && stats.reused_blocks == 1 && stats.kept_blocks == 0 && stats.kept_bytes == 0,
         "and it is counted as reused, with nothing left kept");
  pool.Release(again, kSmallest + 5000);
  pool.Release(other_class, 2 * kSmallest);
}

void TestReleasingTheKeptBlocksUnmapsAllOfThemAndOnlyThem() {
  LargeBlockPool pool;
  void* held = pool.Acquire(kSmallest);
  std::memset(held, 0x11, kSmallest);
  void* freed_a = pool.Acquire(kSmallest);
  void* freed_b = pool.Acquire(4 * kSmallest);
  pool.Release(freed_a, kSmallest);
  pool.Release(freed_b, 4 * kSmallest);

  const std::uint64_t released = pool.ReleaseKeptBlocks();
  Expect(released == 5 * kSmallest, "the release answers with the bytes it unmapped: " + std::to_string(released));
  const LargeBlockPool::Stats stats = pool.stats();
  Expect(stats.kept_blocks == 0 && stats.kept_bytes == 0 && stats.unmapped_blocks == 2, "nothing is kept after it");
  Expect(pool.ReleaseKeptBlocks() == 0, "a second release has nothing to do");

  const auto* bytes = static_cast<const unsigned char*>(held);
  Expect(bytes[0] == 0x11 && bytes[kSmallest - 1] == 0x11, "a block still in use is untouched by the release");
  pool.Release(held, kSmallest);
}

void TestABlockOverTheKeepLimitIsUnmappedWhenItIsReleased() {
  LargeBlockPool pool;
  const std::size_t huge = LargeBlockPool::kMaxKeptBlockBytes + 1;
  void* block = pool.Acquire(huge);
  static_cast<char*>(block)[0] = 1;
  pool.Release(block, huge);
  const LargeBlockPool::Stats stats = pool.stats();
  Expect(stats.kept_blocks == 0 && stats.unmapped_blocks == 1,
         "a block over the keep limit goes back to the system at once, as malloc's own mappings do");
}

void TestAVectorTakesOnlyItsLargeBuffersFromThePool() {
  LargeBlockPool& pool = LargeBlockPool::Process();
  const std::size_t large_count = 2 * kSmallest / sizeof(std::uint64_t);
  if (!LargeBlockPool::Serves(large_count * sizeof(std::uint64_t))) {
    util::LargeVector<std::uint64_t> plain(large_count, 7);
    Expect(plain.back() == 7, "under a sanitizer the vector is an ordinary one");
    return;
  }
  (void)pool.ReleaseKeptBlocks();
  const LargeBlockPool::Stats before = pool.stats();
  {
    util::LargeVector<std::uint64_t> small(64, 1);
    Expect(small.back() == 1, "a small vector works");
  }
  Expect(pool.stats().mapped_blocks == before.mapped_blocks && pool.stats().kept_blocks == 0,
         "a buffer under the pool's floor never reaches the pool");
  const std::uint64_t* first_buffer = nullptr;
  {
    util::LargeVector<std::uint64_t> large(large_count, 3);
    first_buffer = large.data();
    Expect(large.front() == 3 && large.back() == 3, "a large vector holds its elements");
    Expect(pool.stats().mapped_blocks == before.mapped_blocks + 1, "its buffer is one mapped block");
  }
  Expect(pool.stats().kept_blocks == 1, "destroying it keeps the block");
  {
    util::LargeVector<std::uint64_t> next;
    next.reserve(large_count);
    Expect(next.data() == first_buffer && pool.stats().reused_blocks == before.reused_blocks + 1,
           "the next vector of that size reuses the block: no new mapping while work goes on");
  }
  Expect(pool.ReleaseKeptBlocks() == LargeBlockPool::BlockBytesFor(large_count * sizeof(std::uint64_t)),
         "and one release hands it back");
}

void TestThreadsShareThePoolWithoutLosingABlock() {
  LargeBlockPool pool;
  constexpr int kRounds = 400;
  const auto churn = [&pool](std::size_t bytes, unsigned char mark) {
    for (int round = 0; round < kRounds; ++round) {
      auto* block = static_cast<unsigned char*>(pool.Acquire(bytes));
      block[0] = mark;
      block[bytes - 1] = mark;
      Expect(block[0] == mark && block[bytes - 1] == mark, "a block handed out belongs to one holder at a time");
      pool.Release(block, bytes);
    }
  };
  std::thread first(churn, kSmallest, static_cast<unsigned char>(1));
  std::thread second(churn, kSmallest, static_cast<unsigned char>(2));
  std::thread third(churn, 2 * kSmallest, static_cast<unsigned char>(3));
  first.join();
  second.join();
  third.join();
  const LargeBlockPool::Stats stats = pool.stats();
  Expect(stats.mapped_blocks + stats.reused_blocks == 3 * kRounds,
         "every acquire was either a fresh mapping or a reuse");
  Expect(stats.kept_blocks == stats.mapped_blocks, "and every mapped block came back to be kept");
}

}

void RegisterLargeBlockPoolTests(std::vector<TestCase>& tests) {
  AddTest(tests, "LargeBlockPool/AReleasedBlockServesTheNextRequestOfItsSizeClass",
          TestAReleasedBlockServesTheNextRequestOfItsSizeClass);
  AddTest(tests, "LargeBlockPool/ReleasingTheKeptBlocksUnmapsAllOfThemAndOnlyThem",
          TestReleasingTheKeptBlocksUnmapsAllOfThemAndOnlyThem);
  AddTest(tests, "LargeBlockPool/ABlockOverTheKeepLimitIsUnmappedWhenItIsReleased",
          TestABlockOverTheKeepLimitIsUnmappedWhenItIsReleased);
  AddTest(tests, "LargeBlockPool/AVectorTakesOnlyItsLargeBuffersFromThePool",
          TestAVectorTakesOnlyItsLargeBuffersFromThePool);
  AddTest(tests, "LargeBlockPool/ThreadsShareThePoolWithoutLosingABlock", TestThreadsShareThePoolWithoutLosingABlock);
}

}
