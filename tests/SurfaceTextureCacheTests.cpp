#include "TestSupport.h"

#include "support/SoftwareCanvas.h"
#include "support/TinyPhoto.h"
#include "support/TinyPng.h"

#include "project/ProjectBackgroundExecutor.h"
#include "render/ExifOrientation.h"
#include "render/RasterDecode.h"
#include "render/SurfaceTextureCache.h"
#include "util/Waker.h"

#include <future>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::project::ProjectBackgroundExecutor;
using microide::render::SurfaceTextureCache;

void TestFailedHashSetIsBounded() {
  ProjectBackgroundExecutor executor;
  SurfaceTextureCache cache(executor);

  const std::vector<std::byte> garbage(16, std::byte{0x7F});

  constexpr std::size_t kRequests = 2600;
  for (std::size_t i = 0; i < kRequests; ++i) {
    std::vector<std::byte> bytes = garbage;
    cache.Request(static_cast<std::uint64_t>(i + 1), SurfaceTextureCache::RasterFormat::Png,
                  std::move(bytes), 0, 0);
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (std::chrono::steady_clock::now() < deadline) {
    cache.Upload(nullptr);
    const std::size_t count = cache.failed_hash_count();
    Expect(count <= 1024, "failed-hash set must never exceed kMaxFailedHashes");
    if (cache.in_flight_encoded_bytes() == 0 && cache.pending_decoded_bytes() == 0) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  cache.Upload(nullptr);
  Expect(cache.failed_hash_count() <= 1024,
         "after draining, the failure set is still bounded by the cap");
  Expect(cache.failed_hash_count() == 1024,
         "requesting > 2x the cap of distinct invalid images fills the bounded set to the cap");

  executor.Shutdown();
}

constexpr std::size_t kTinyPngIdatLengthAt = 33;

void SetIdatLength(std::vector<std::byte>& png, std::uint32_t length) {
  for (std::size_t i = 0; i < 4; ++i) {
    png[kTinyPngIdatLengthAt + i] = static_cast<std::byte>(length >> (24 - 8 * i));
  }
}

void TestAPngDecodesWhenEveryChunkFitsTheInput() {
  std::vector<std::uint8_t> rgba;
  int width = 0;
  int height = 0;
  Expect(render::DecodeRasterToRgba(TinyPng(), rgba, width, height), "a well-formed PNG decodes");
  Expect(width == kTinyPngWidth && height == kTinyPngHeight &&
             rgba.size() == static_cast<std::size_t>(kTinyPngWidth * kTinyPngHeight * 4),
         "it decodes to its own size");
}

void TestAPngWhoseChunkClaimsMoreThanTheInputIsRejected() {
  std::vector<std::byte> png = TinyPng();
  Expect(static_cast<std::uint8_t>(png[kTinyPngIdatLengthAt + 3]) == 0x12, "the IDAT length sits where the test says");
  const std::size_t after_header = kTinyPngIdatLengthAt + 8;
  for (const std::uint32_t length : {static_cast<std::uint32_t>(png.size() - after_header + 1), 0x40000000u}) {
    std::vector<std::byte> claimed = png;
    SetIdatLength(claimed, length);
    std::vector<std::uint8_t> rgba{1, 2, 3};
    int width = 7;
    int height = 7;
    Expect(!render::DecodeRasterToRgba(claimed, rgba, width, height),
           "a chunk longer than the bytes after its header is rejected: " + std::to_string(length));
    Expect(rgba.empty() && width == 0 && height == 0, "a rejected PNG leaves nothing behind");
  }
}

void TestAPhotoIsDecodedUpright() {
  struct Case {
    int orientation;
    bool sideways;
    std::string_view dark_side;
    std::string_view turned;
  };
  constexpr std::array<Case, 8> kCases{{{1, false, "left", "abcdef"},
                                        {2, false, "right", "cbafed"},
                                        {3, false, "right", "fedcba"},
                                        {4, false, "left", "defabc"},
                                        {5, true, "top", "adbecf"},
                                        {6, true, "top", "daebfc"},
                                        {7, true, "bottom", "fcebda"},
                                        {8, true, "bottom", "cfbead"}}};
  std::vector<std::uint8_t> letters;
  for (const char letter : std::string_view("abcdef")) {
    letters.insert(letters.end(), 4, static_cast<std::uint8_t>(letter));
  }
  for (const Case& c : kCases) {
    for (const bool little_endian : {false, true}) {
      const std::string name = "orientation " + std::to_string(c.orientation) + (little_endian ? " (II)" : " (MM)");
      const std::vector<std::byte> photo = TinyPhoto(c.orientation, little_endian);
      std::vector<std::uint8_t> rgba;
      int width = 0;
      int height = 0;
      Expect(render::DecodeRasterToRgba(photo, rgba, width, height), name + " decodes");
      Expect(width == (c.sideways ? kTinyPhotoHeight : kTinyPhotoWidth) &&
                 height == (c.sideways ? kTinyPhotoWidth : kTinyPhotoHeight),
             name + " has its upright size: " + std::to_string(width) + "x" + std::to_string(height));
      const auto is_dark = [&](int x, int y) { return rgba[static_cast<std::size_t>(y * width + x) * 4] < 128; };
      const std::string_view dark = is_dark(0, 0) ? (is_dark(width - 1, 0) ? "top" : "left")
                                                  : (is_dark(width - 1, 0) ? "right" : "bottom");
      Expect(dark == c.dark_side, name + " has its dark half at the " + std::string(dark));
      int columns = 3;
      int rows = 2;
      const std::vector<std::uint8_t> turned =
          render::TurnedUpright(letters, columns, rows, render::JpegOrientation(photo));
      std::string shown;
      for (std::size_t i = 0; i < turned.size(); i += 4) {
        shown.push_back(static_cast<char>(turned[i]));
      }
      Expect(shown == c.turned && columns == (c.sideways ? 2 : 3), name + " turns abc/def into " + shown);
    }
  }
}

void TestAPhotoWithABrokenOrientationIsShownAsItIs() {
  for (const int orientation : {0, 9}) {
    Expect(render::JpegOrientation(TinyPhoto(orientation, true)).Upright(), "an unknown orientation turns nothing");
  }
  const std::vector<std::byte> photo = TinyPhoto(6, true);
  constexpr std::size_t kEndOfOrientation = 2 + 4 + 6 + 8 + 2 + 12;
  for (std::size_t size = 0; size < kEndOfOrientation; ++size) {
    Expect(render::JpegOrientation(std::span(photo).first(size)).Upright(),
           "a photo cut short turns nothing: " + std::to_string(size));
  }
  Expect(render::JpegOrientation(TinyPng()).Upright(), "a PNG has none");
}

void TestPendingDecodedBytesAreBounded() {
  ProjectBackgroundExecutor executor;
  constexpr std::size_t kPendingBudget = 4u * 1024 * 1024;
  SurfaceTextureCache cache(executor, SurfaceTextureCache::kDefaultVramBudgetBytes, kPendingBudget);

  constexpr int kW = 512;
  constexpr int kH = 512;
  const std::size_t kImageBytes = static_cast<std::size_t>(kW) * kH * 4;
  constexpr std::size_t kRequests = 32;

  for (std::size_t i = 0; i < kRequests; ++i) {
    std::vector<std::byte> rgba(kImageBytes, std::byte{0x40});
    cache.Request(static_cast<std::uint64_t>(i + 1), SurfaceTextureCache::RasterFormat::Rgba8,
                  std::move(rgba), kW, kH);
  }

  std::size_t peak = 0;
  for (bool decoding = true; decoding;) {
    decoding = cache.in_flight_encoded_bytes() > 0;
    const std::size_t pending = cache.pending_decoded_bytes();
    peak = std::max(peak, pending);
    Expect(pending <= kPendingBudget,
           "pending decoded bytes must never exceed the host-memory budget");
    std::this_thread::yield();
  }

  Expect(peak > 0, "the decode backlog should have accumulated toward the budget");
  cache.Upload(nullptr);
  Expect(cache.pending_decoded_bytes() == 0, "Upload drains the pending decoded backlog to zero");

  executor.Shutdown();
}

void TestInFlightEncodedBytesAreBounded() {
  ProjectBackgroundExecutor executor;
  constexpr std::size_t kEncodedBudget = 1u * 1024 * 1024;
  SurfaceTextureCache cache(executor, SurfaceTextureCache::kDefaultVramBudgetBytes,
                            SurfaceTextureCache::kMaxPendingDecodedBytes, kEncodedBudget);

  std::atomic<bool> release{false};
  executor.Post([&release]() {
    while (!release.load(std::memory_order_acquire)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });

  constexpr std::size_t kRasterBytes = 256u * 1024;
  constexpr std::size_t kRequests = 50;
  for (std::size_t i = 0; i < kRequests; ++i) {
    std::vector<std::byte> bytes(kRasterBytes, std::byte{0x7F});
    cache.Request(static_cast<std::uint64_t>(i + 1), SurfaceTextureCache::RasterFormat::Png,
                  std::move(bytes), 0, 0);
    Expect(cache.in_flight_encoded_bytes() <= kEncodedBudget,
           "in-flight encoded bytes must never exceed the budget");
  }
  Expect(cache.in_flight_encoded_bytes() <= kEncodedBudget,
         "the in-flight encoded budget bounds the retained encoded payload");
  Expect(cache.in_flight_encoded_bytes() > 0,
         "some requests were charged (the worker is stalled, nothing drained)");

  release.store(true, std::memory_order_release);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (cache.in_flight_encoded_bytes() != 0 &&
         std::chrono::steady_clock::now() < deadline) {
    cache.Upload(nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  Expect(cache.in_flight_encoded_bytes() == 0,
         "after the worker drains, all encoded reservations are released");
  Expect(cache.failed_hash_count() < kRequests,
         "backpressure dropped requests past the encoded budget (not all decoded)");

  executor.Shutdown();
}

void TestTextureCreateFailureFoldsIntoBoundedFifo() {
  ProjectBackgroundExecutor executor;
  SurfaceTextureCache cache(executor);
  cache.SetTextureFactoryForTesting(
      [](SDL_Renderer*, int, int) -> SDL_Texture* { return nullptr; });
  SDL_Renderer* const fake_renderer = reinterpret_cast<SDL_Renderer*>(0x1);

  constexpr int kW = 2;
  constexpr int kH = 2;
  const std::size_t kImageBytes = static_cast<std::size_t>(kW) * kH * 4;
  const std::uint64_t hash = 42;

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (cache.failed_hash_count() == 0 &&
         std::chrono::steady_clock::now() < deadline) {
    std::vector<std::byte> rgba(kImageBytes, std::byte{0x40});
    cache.Request(hash, SurfaceTextureCache::RasterFormat::Rgba8, std::move(rgba), kW, kH);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    cache.Upload(fake_renderer);
  }

  Expect(cache.failed_hash_count() == 1,
         "a permanent texture-create failure must be recorded in the bounded failure FIFO");
  Expect(cache.failed_hash_count() <= 1024,
         "the folded texture-create failures stay under kMaxFailedHashes");

  executor.Shutdown();
}

void TestATextureThatTookNoPixelsIsNotKept() {
  ProjectBackgroundExecutor executor;
  SurfaceTextureCache cache(executor);
  SoftwareCanvas canvas(16, 16);
  int created = 0;
  cache.SetTextureFactoryForTesting([&created](SDL_Renderer* renderer, int width, int height) {
    SDL_Texture* const gone =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, height);
    SDL_DestroyTexture(gone);
    ++created;
    return gone;
  });
  cache.Request(7, SurfaceTextureCache::RasterFormat::Rgba8, std::vector<std::byte>(16, std::byte{0x40}), 2, 2);
  std::promise<void> decoded;
  executor.Post([&decoded] { decoded.set_value(); });
  decoded.get_future().wait();
  cache.Upload(canvas.renderer());
  Expect(created == 1, "fixture: the image was decoded and a texture made for it");
  Expect(cache.Lookup(7) == nullptr && !cache.Requested(7),
         "a texture that did not take the image's pixels is let go, and the image can be asked for again");
}

void TestDroppedTexturesCanBeAskedForAgain() {
  ProjectBackgroundExecutor executor;
  SurfaceTextureCache cache(executor);
  SoftwareCanvas canvas(16, 16);
  const auto show = [&] {
    cache.Request(7, SurfaceTextureCache::RasterFormat::Rgba8, std::vector<std::byte>(16, std::byte{0x40}), 2, 2);
    std::promise<void> decoded;
    executor.Post([&decoded] { decoded.set_value(); });
    decoded.get_future().wait();
    cache.Upload(canvas.renderer());
    return cache.Lookup(7) != nullptr;
  };
  Expect(show(), "fixture: the picture has a texture");
  const std::uint64_t residency = cache.residency_generation();
  cache.DropTextures();
  Expect(cache.Lookup(7) == nullptr && !cache.Requested(7), "the texture went away with its device");
  Expect(cache.residency_generation() != residency, "and who shows the picture is told to load it again");
  Expect(show(), "which gives it a texture of the new device");
}

struct KeptPictures {
  static constexpr int kSide = 8;
  static constexpr std::size_t kBytes = 8u * 8u * 4u;

  explicit KeptPictures(std::size_t textures, std::size_t sources = 16)
      : cache(executor, textures * kBytes, SurfaceTextureCache::kMaxPendingDecodedBytes,
              SurfaceTextureCache::kMaxInFlightEncodedBytes, sources * kBytes) {}

  void Publish(std::uint64_t hash) {
    cache.Request(hash, SurfaceTextureCache::RasterFormat::Rgba8, std::vector<std::byte>(kBytes, std::byte{0x40}),
                  kSide, kSide, SurfaceTextureCache::Source::Kept);
    Settle();
  }

  void Settle() {
    std::promise<void> decoded;
    executor.Post([&decoded] { decoded.set_value(); });
    decoded.get_future().wait();
    cache.Upload(canvas.renderer());
  }

  bool Shows(std::uint64_t hash) { return cache.Lookup(hash) != nullptr; }

  SoftwareCanvas canvas{16, 16};
  ProjectBackgroundExecutor executor;
  SurfaceTextureCache cache;
};

void TestAKeptPictureComesBackAfterItsTextureWasDropped() {
  KeptPictures pictures(4);
  pictures.Publish(1);
  Expect(pictures.Shows(1), "fixture: the picture has a texture");
  pictures.cache.DropTextures();
  Expect(!pictures.Shows(1), "its texture went away with the device");
  pictures.Settle();
  Expect(pictures.Shows(1), "drawing it brings it back without its plugin");
}

void TestAnEvictedKeptPictureComesBackWhenItIsShownAgain() {
  KeptPictures pictures(2);
  pictures.Publish(1);
  pictures.Publish(2);
  pictures.Publish(3);
  Expect(!pictures.Shows(1), "fixture: the third picture evicted the first");
  pictures.Settle();
  Expect(pictures.Shows(1), "the first is back once it was drawn");
  Expect(pictures.cache.cached_count() == 2, "within the budget");
}

void TestPicturesShownTogetherOverTheBudgetDoNotEvictEachOther() {
  KeptPictures pictures(2);
  for (const std::uint64_t hash : {1, 2, 3}) {
    pictures.Publish(hash);
  }
  const auto draw_all = [&] {
    for (const std::uint64_t hash : {1, 2, 3}) {
      (void)pictures.Shows(hash);
    }
  };
  draw_all();
  const std::uint64_t residency = pictures.cache.residency_generation();
  for (int frame = 0; frame < 5; ++frame) {
    pictures.Settle();
    draw_all();
  }
  Expect(pictures.cache.residency_generation() == residency, "a frame that cannot hold them all settles");
  Expect(pictures.Shows(2) && pictures.Shows(3), "with the pictures that fit");
  pictures.Settle();
  pictures.Settle();
  (void)pictures.Shows(1);
  pictures.Settle();
  Expect(pictures.Shows(1), "and shows the one that did not fit when it is drawn without the others");
}

void TestKeptSourcesStayWithinTheirBudget() {
  KeptPictures pictures(8, 2);
  pictures.Publish(1);
  pictures.Publish(2);
  Expect(pictures.Shows(1), "fixture: the first picture was shown after the second came");
  pictures.Publish(3);
  Expect(pictures.cache.kept_source_bytes() == 2 * KeptPictures::kBytes, "two sources fit");
  pictures.cache.DropTextures();
  for (const std::uint64_t hash : {1, 2, 3}) {
    (void)pictures.Shows(hash);
  }
  pictures.Settle();
  Expect(pictures.Shows(1) && pictures.Shows(3), "the sources of the pictures shown last are kept");
  Expect(!pictures.Shows(2), "the source that was not shown for longest is gone");
}

void TestTheSourceOfABrokenPictureIsNotKept() {
  KeptPictures pictures(4);
  pictures.cache.Request(9, SurfaceTextureCache::RasterFormat::Png, std::vector<std::byte>(16, std::byte{0x7f}), 0, 0,
                         SurfaceTextureCache::Source::Kept);
  pictures.Settle();
  Expect(!pictures.Shows(9) && pictures.cache.kept_source_bytes() == 0, "bytes that are no picture are let go");
}

void UploadRasters(SurfaceTextureCache& cache, SDL_Renderer* renderer, std::uint64_t first_hash,
                   int count) {
  constexpr int kW = 8;
  constexpr int kH = 8;
  const std::size_t image_bytes = static_cast<std::size_t>(kW) * kH * 4;
  for (int i = 0; i < count; ++i) {
    std::vector<std::byte> rgba(image_bytes, std::byte{0x7f});
    cache.Request(first_hash + static_cast<std::uint64_t>(i),
                  SurfaceTextureCache::RasterFormat::Rgba8, std::move(rgba), kW, kH);
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    cache.Upload(renderer);
    if (cache.cached_count() > 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      cache.Upload(renderer);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

void TestVramBudgetEvictsLeastRecentlyUsed() {
  SoftwareCanvas canvas(64, 64);
  ProjectBackgroundExecutor executor;
  constexpr std::size_t kTextureBytes = 8u * 8u * 4u;
  SurfaceTextureCache cache(executor, kTextureBytes * 2);

  UploadRasters(cache, canvas.renderer(), 1000, 4);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (cache.cached_count() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    cache.Upload(canvas.renderer());
  }

  Expect(cache.cached_count() > 0,
         "a real software renderer must actually create textures, or this proves nothing");
  Expect(cache.cached_count() <= 2,
         "the VRAM budget must evict down to two 8x8 textures rather than keeping all four");

  executor.Shutdown();
}

void TestUploadWithNoRendererDoesNotPermanentlySuppressTheImage() {
  SoftwareCanvas canvas(64, 64);
  ProjectBackgroundExecutor executor;
  SurfaceTextureCache cache(executor);

  constexpr int kW = 8;
  constexpr int kH = 8;
  std::vector<std::byte> rgba(static_cast<std::size_t>(kW) * kH * 4, std::byte{0x33});
  cache.Request(4242, SurfaceTextureCache::RasterFormat::Rgba8, std::move(rgba), kW, kH);

  for (int i = 0; i < 5; ++i) {
    cache.Upload(nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  Expect(cache.cached_count() == 0, "no renderer means no texture was created");
  Expect(cache.failed_hash_count() == 0,
         "a missing renderer is not a decode failure and must not be recorded as one");

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (cache.cached_count() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::vector<std::byte> retry(static_cast<std::size_t>(kW) * kH * 4, std::byte{0x33});
    cache.Request(4242, SurfaceTextureCache::RasterFormat::Rgba8, std::move(retry), kW, kH);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    cache.Upload(canvas.renderer());
  }
  Expect(cache.cached_count() == 1,
         "the same hash re-decodes once a renderer exists rather than staying suppressed");
  Expect(cache.failed_hash_count() == 0, "and it was never recorded as a failure");

  executor.Shutdown();
}

void TestASizeTakenAfterItsDecodeWasDroppedIsNotKept() {
  ProjectBackgroundExecutor executor;
  SurfaceTextureCache cache(executor, SurfaceTextureCache::kDefaultVramBudgetBytes, 1);
  constexpr std::uint64_t kHash = 9100;
  cache.Request(kHash, SurfaceTextureCache::RasterFormat::Rgba8, std::vector<std::byte>(16, std::byte{0x40}), 2, 2);
  std::promise<void> decoded;
  executor.Post([&decoded]() { decoded.set_value(); });
  decoded.get_future().wait();
  cache.Upload(nullptr);
  Expect(cache.TakeDecodedSizes().size() == 1, "fixture: the decode over the pending budget still reports its size");
  Expect(!cache.DecodedSize(kHash).has_value(),
         "a size taken after the upload dropped its decode waits for no upload and is not kept");
}

void TestDecodeReportsTheEncodedSizeAndWakes() {
  ProjectBackgroundExecutor executor;
  SurfaceTextureCache cache(executor);
  constexpr microide::util::WakeChannel kChannel = 77;
  cache.SetWakeChannel(kChannel);
  std::atomic<int> wakes{0};
  microide::util::SetWakePusherForTesting([&wakes](microide::util::WakeChannel channel) {
    if (channel == kChannel) {
      wakes.fetch_add(1);
    }
    return true;
  });

  constexpr std::uint64_t kHash = 9001;
  cache.Request(kHash, SurfaceTextureCache::RasterFormat::Png, TinyPng(), 0,
                0);
  cache.Request(kHash + 1, SurfaceTextureCache::RasterFormat::Png,
                std::vector<std::byte>(16, std::byte{0x7F}), 0, 0);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  std::vector<SurfaceTextureCache::RasterSize> sizes;
  while (sizes.empty() && std::chrono::steady_clock::now() < deadline) {
    sizes = cache.TakeDecodedSizes();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  executor.Shutdown();
  for (const SurfaceTextureCache::RasterSize& size : cache.TakeDecodedSizes()) {
    sizes.push_back(size);
  }
  microide::util::SetWakePusherForTesting(nullptr);

  Expect(sizes.size() == 1 && sizes[0].hash == kHash && sizes[0].width == kTinyPngWidth &&
             sizes[0].height == kTinyPngHeight,
         "the decode reports the image's own size, and a failed decode reports none");
  Expect(wakes.load() == 1, "one wake per successful decode: " + std::to_string(wakes.load()));
  const auto known = cache.DecodedSize(kHash);
  Expect(known.has_value() && known->width == kTinyPngWidth && known->height == kTinyPngHeight,
         "a taken size answers DecodedSize before anything uploads it");
  Expect(!cache.DecodedSize(kHash + 1).has_value(), "a failed decode has no size");

  SoftwareCanvas canvas(32, 32);
  cache.Upload(canvas.renderer());
  const auto uploaded = cache.DecodedSize(kHash);
  Expect(cache.cached_count() == 1 && uploaded.has_value() &&
             uploaded->height == kTinyPngHeight,
         "after the upload the texture entry answers DecodedSize");
}

}

void RegisterSurfaceTextureCacheTests(std::vector<TestCase>& tests) {
  AddTest(tests, "RasterDecode/APngDecodesWhenEveryChunkFitsTheInput", TestAPngDecodesWhenEveryChunkFitsTheInput);
  AddTest(tests, "RasterDecode/APhotoIsDecodedUpright", TestAPhotoIsDecodedUpright);
  AddTest(tests, "RasterDecode/APhotoWithABrokenOrientationIsShownAsItIs", TestAPhotoWithABrokenOrientationIsShownAsItIs);
  AddTest(tests, "RasterDecode/APngWhoseChunkClaimsMoreThanTheInputIsRejected",
          TestAPngWhoseChunkClaimsMoreThanTheInputIsRejected);
  AddTest(tests, "SurfaceTextureCache/VramBudgetEvictsLeastRecentlyUsed",
          TestVramBudgetEvictsLeastRecentlyUsed);
  AddTest(tests, "SurfaceTextureCache/ASizeTakenAfterItsDecodeWasDroppedIsNotKept",
          TestASizeTakenAfterItsDecodeWasDroppedIsNotKept);
  AddTest(tests, "SurfaceTextureCache/UploadWithNoRendererDoesNotPermanentlySuppressTheImage",
          TestUploadWithNoRendererDoesNotPermanentlySuppressTheImage);
  AddTest(tests, "SurfaceTextureCache/FailedHashSetIsBounded", TestFailedHashSetIsBounded);
  AddTest(tests, "SurfaceTextureCache/PendingDecodedBytesAreBounded",
          TestPendingDecodedBytesAreBounded);
  AddTest(tests, "SurfaceTextureCache/TextureCreateFailureFoldsIntoBoundedFifo",
          TestTextureCreateFailureFoldsIntoBoundedFifo);
  AddTest(tests, "SurfaceTextureCache/DroppedTexturesCanBeAskedForAgain", TestDroppedTexturesCanBeAskedForAgain);
  AddTest(tests, "SurfaceTextureCache/AKeptPictureComesBackAfterItsTextureWasDropped",
          TestAKeptPictureComesBackAfterItsTextureWasDropped);
  AddTest(tests, "SurfaceTextureCache/AnEvictedKeptPictureComesBackWhenItIsShownAgain",
          TestAnEvictedKeptPictureComesBackWhenItIsShownAgain);
  AddTest(tests, "SurfaceTextureCache/PicturesShownTogetherOverTheBudgetDoNotEvictEachOther",
          TestPicturesShownTogetherOverTheBudgetDoNotEvictEachOther);
  AddTest(tests, "SurfaceTextureCache/KeptSourcesStayWithinTheirBudget", TestKeptSourcesStayWithinTheirBudget);
  AddTest(tests, "SurfaceTextureCache/TheSourceOfABrokenPictureIsNotKept", TestTheSourceOfABrokenPictureIsNotKept);
  AddTest(tests, "SurfaceTextureCache/ATextureThatTookNoPixelsIsNotKept", TestATextureThatTookNoPixelsIsNotKept);
  AddTest(tests, "SurfaceTextureCache/InFlightEncodedBytesAreBounded",
          TestInFlightEncodedBytesAreBounded);
  AddTest(tests, "SurfaceTextureCache/DecodeReportsTheEncodedSizeAndWakes",
          TestDecodeReportsTheEncodedSizeAndWakes);
}

}
