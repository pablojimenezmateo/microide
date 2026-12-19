#include "render/TextRenderer.h"

#include "render/DrawRecorder.h"
#include "render/DevicePixelSnap.h"
#include "render/PaintElement.h"
#include "render/ScopedRenderClip.h"

#include <algorithm>
#include <optional>
#include <vector>

#include "util/PerformanceCounters.h"
#include "util/StartupTrace.h"
#include "util/StringUtil.h"

namespace microide::render {

namespace {

constexpr std::size_t kWidthCacheCapacity = 4096;

}

TextRenderer::TextRenderer() : TextRenderer(std::make_shared<TextBackendPool>()) {}

TextRenderer::TextRenderer(std::shared_ptr<TextBackendPool> pool) : pool_(std::move(pool)) {
  (void) pool_->Acquire(font_, backend_);
  ClearCaches();
}

TextRenderer::~TextRenderer() = default;

void TextRenderer::EnsureInitialized(SDL_Renderer* renderer,
                                     float presentation_scale_x,
                                     float presentation_scale_y) {
  pool_->Bind(renderer, presentation_scale_x, presentation_scale_y);
  if (!initialized_) {
    util::StartupTrace::Scope trace_scope("TextRenderer::EnsureInitialized");
    initialized_ = true;
    (void) AcquireBackend();
  }
  for (const std::unique_ptr<TextRenderer>& face : faces_) {
    if (face != nullptr) {
      face->EnsureInitialized(renderer, presentation_scale_x, presentation_scale_y);
    }
  }
  ValidateCaches();
}

bool TextRenderer::SetFontPointSize(float points) {
  const float point_size = FontRequest::ClampPointSize(points);
  if (font_.point_size == point_size) {
    return false;
  }
  FontRequest font = font_;
  font.point_size = point_size;
  return RequestFont(std::move(font));
}

bool TextRenderer::SetFontFamily(std::string_view family) {
  if (font_.family == family) {
    return false;
  }
  FontRequest font = font_;
  font.family = std::string(family);
  return RequestFont(std::move(font));
}

bool TextRenderer::RequestFont(FontRequest font) {
  if (font == font_) {
    return false;
  }
  for (const std::unique_ptr<TextRenderer>& face : faces_) {
    if (face != nullptr) {
      FontRequest styled = font;
      styled.style = face->font_.style;
      (void) face->RequestFont(std::move(styled));
    }
  }
  font_ = std::move(font);
  return AcquireBackend();
}

bool TextRenderer::AcquireBackend() {
  const bool changed = pool_->Acquire(font_, backend_);
  if (changed) {
    ClearCaches();
  }
  return changed;
}

const TextRenderer& TextRenderer::Face(util::FontStyle style) const {
  if (style == util::FontStyle::Regular || style == font_.style) {
    return *this;
  }
  std::unique_ptr<TextRenderer>& face = faces_[static_cast<std::size_t>(style) - 1];
  if (face == nullptr) {
    face = std::make_unique<TextRenderer>(pool_);
    FontRequest styled = font_;
    styled.style = style;
    face->initialized_ = initialized_;
    (void) face->RequestFont(std::move(styled));
  }
  face->ValidateCaches();
  return *face;
}

std::vector<std::string> TextRenderer::FixedWidthFontFamilies() const {
  return backend_->FixedWidthFontFamilies();
}

float TextRenderer::CharWidth() const {
  return backend_->CharWidth();
}

float TextRenderer::LineHeight() const {
  return backend_->LineHeight();
}

TextClipPadding TextRenderer::ClipPadding() const {
  return backend_->ClipPadding();
}

TextInkBand TextRenderer::CountInk() const {
  return backend_->CountInk();
}

float TextRenderer::MeasureWidth(std::string_view text) const {
  if (text.empty()) {
    return 0.0f;
  }

  constexpr std::size_t kMaxMeasureBytes = 8192;
  if (text.size() > kMaxMeasureBytes) {
    ++width_cache_queries_;
    util::AddPerformanceCounter(util::PerfCounterId::RenderTextWidthCacheQueries);
    const std::string_view clipped =
        text.substr(0, util::Utf8ByteBudgetPrefixLength(text, kMaxMeasureBytes));
    measured_bytes_ += clipped.size();
    return backend_->MeasureWidth(clipped);
  }
  measured_bytes_ += text.size();

  if (const std::optional<float> cheap = backend_->MeasureWidthIfCheap(text); cheap.has_value()) {
    ++width_cache_queries_;
    ++width_cache_hits_;
    util::AddPerformanceCounter(util::PerfCounterId::RenderTextWidthCacheQueries);
    util::AddPerformanceCounter(util::PerfCounterId::RenderTextWidthCacheHits);
    return *cheap;
  }

  ValidateCaches();
  ++width_cache_queries_;
  util::AddPerformanceCounter(util::PerfCounterId::RenderTextWidthCacheQueries);
  const auto cached = width_cache_.find(text);
  if (cached != width_cache_.end()) {
    ++width_cache_hits_;
    util::AddPerformanceCounter(util::PerfCounterId::RenderTextWidthCacheHits);
    return cached->second;
  }

  const float width = backend_->MeasureWidth(text);
  RememberMeasuredWidth(std::string(text), width);
  return width;
}

std::string_view TextRenderer::BackendName() const {
  return backend_->Name();
}

std::string TextRenderer::TruncateToWidth(std::string_view text, float max_width) const {
  return std::string(TruncateToWidthEphemeralView(text, max_width));
}

std::string_view TextRenderer::TruncateToWidthEphemeralView(std::string_view text, float max_width) const {
  if (max_width <= 0.0f || text.empty()) {
    return {};
  }
  if (MeasureWidth(text) <= max_width) {
    return text;
  }

  static constexpr std::string_view kEllipsis = "\xE2\x80\xA6";
  const float ellipsis_width = MeasureWidth(kEllipsis);
  if (ellipsis_width >= max_width) {
    return {};
  }

  const std::size_t fit_length = FittingPrefixLength(text, max_width - ellipsis_width);

  thread_local std::string truncated;
  truncated.assign(text.substr(0, fit_length));
  truncated.append(kEllipsis);
  return truncated;
}

std::string_view TextRenderer::TruncateMiddleEphemeralView(std::string_view text, float max_width) const {
  if (max_width <= 0.0f || text.empty()) {
    return {};
  }
  if (MeasureWidth(text) <= max_width) {
    return text;
  }
  static constexpr std::string_view kEllipsis = "\xE2\x80\xA6";
  const float room = max_width - MeasureWidth(kEllipsis);
  if (room < 0.0f) {
    return {};
  }
  const std::string_view head = text.substr(0, FittingPrefixLength(text, room * 0.5f));
  const std::string_view tail = text.substr(FittingSuffixStart(text, room - MeasureWidth(head)));
  thread_local std::string truncated;
  truncated.assign(head);
  truncated.append(kEllipsis);
  truncated.append(tail);
  return truncated;
}

std::string_view TextRenderer::FitWholeSegmentsEphemeralView(std::string_view text, std::string_view separator,
                                                             float max_width) const {
  if (MeasureWidth(text) <= max_width) {
    return text;
  }
  for (std::size_t end = text.rfind(separator); end != std::string_view::npos && end > 0;
       end = text.rfind(separator, end - 1)) {
    if (const std::string_view whole = text.substr(0, end); MeasureWidth(whole) <= max_width) {
      return whole;
    }
  }
  return TruncateToWidthEphemeralView(text.substr(0, text.find(separator)), max_width);
}

std::size_t TextRenderer::FittingSuffixStart(std::string_view text, float max_width) const {
  thread_local std::vector<std::size_t> starts;
  starts.clear();
  for (std::size_t offset = 0; offset < text.size(); offset += util::Utf8SequenceLength(text, offset)) {
    starts.push_back(offset);
  }
  starts.push_back(text.size());
  std::size_t low = 0;
  std::size_t high = starts.size() - 1;
  while (low < high) {
    const std::size_t mid = low + (high - low) / 2;
    if (MeasureWidth(text.substr(starts[mid])) <= max_width) {
      high = mid;
    } else {
      low = mid + 1;
    }
  }
  return starts[low];
}

std::size_t TextRenderer::FittingPrefixLength(std::string_view text, float max_width) const {
  thread_local std::vector<std::size_t> boundaries;
  boundaries.clear();
  std::size_t scanned = 0;
  const auto scan_to = [&](std::size_t codepoints) {
    while (boundaries.size() < codepoints && scanned < text.size()) {
      scanned += util::Utf8SequenceLength(text, scanned);
      boundaries.push_back(scanned);
    }
    return std::min(codepoints, boundaries.size());
  };
  const auto prefix_fits = [&](std::size_t codepoints) {
    return MeasureWidth(text.substr(0, boundaries[codepoints - 1])) <= max_width;
  };
  std::size_t fit = 0;
  std::size_t miss = 0;
  for (std::size_t probe = 1; miss == 0; probe *= 2) {
    const std::size_t count = scan_to(probe);
    if (count <= fit) {
      break;
    }
    if (prefix_fits(count)) {
      fit = count;
    } else {
      miss = count;
    }
  }
  for (std::size_t low = fit + 1, high = miss; low < high;) {
    const std::size_t mid = low + (high - low) / 2;
    if (prefix_fits(mid)) {
      fit = mid;
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  return fit == 0 ? 0 : boundaries[fit - 1];
}

std::size_t TextRenderer::FittingPrefixLengthOfAtLeastOneCodepoint(std::string_view text, float max_width) const {
  return std::max(FittingPrefixLength(text, max_width), std::min(text.size(), util::Utf8SequenceLength(text, 0)));
}

TextRendererCacheStats TextRenderer::CacheStats() const {
  return TextRendererCacheStats{
      .width_cache_queries = width_cache_queries_,
      .width_cache_hits = width_cache_hits_,
      .measured_bytes = measured_bytes_,
  };
}

void TextRenderer::ResetCacheStats() const {
  width_cache_queries_ = 0;
  width_cache_hits_ = 0;
  measured_bytes_ = 0;
}

void TextRenderer::DrawString(SDL_Renderer* renderer,
                              float x,
                              float y,
                              SDL_Color color,
                              std::string_view text) const {
  if (renderer == nullptr || text.empty()) {
    return;
  }
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->Text(renderer, DrawRecorder::Op::Text,
                   {.x = x, .y = y, .width = MeasureWidth(text), .color = color, .text = text});
    return;
  }
  ValidateCaches();
  if (PaintOverrunRecordingEnabled()) {
    NotePaint(renderer, SDL_FRect{x, y, MeasureWidth(text), LineHeight()});
  }
  backend_->DrawString(renderer, texture_cache_, x, y, color, text);
}

void TextRenderer::NoteRuns(SDL_Renderer* renderer, const TextRun* runs, std::size_t count) const {
  if (!PaintOverrunRecordingEnabled()) {
    return;
  }
  for (std::size_t i = 0; i < count; ++i) {
    if (!runs[i].text.empty()) {
      NotePaint(renderer, SDL_FRect{runs[i].x, runs[i].y, MeasureWidth(runs[i].text), LineHeight()});
    }
  }
}

void TextRenderer::DrawCountInBand(SDL_Renderer* renderer, float x, const SDL_FRect& band, SDL_Color color,
                                   std::string_view text) const {
  if (renderer == nullptr || text.empty() || band.w <= 0.0f || band.h <= 0.0f) {
    return;
  }
  const float width = MeasureWidth(text);
  const TextInkBand ink = CountInk();
  const float y =
      SnapToDevicePixel(band.y + (band.h - ink.height) * 0.5f - ink.top, RendererDeviceScale(renderer).y);
  const SDL_FRect drawn{x, band.y, std::min(width, band.x + band.w - x), band.h};
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->Text(renderer, DrawRecorder::Op::Text,
                   {.x = x, .y = y, .width = width, .color = color, .text = text, .extent = drawn});
    return;
  }
  ValidateCaches();
  if (PaintOverrunRecordingEnabled()) {
    NotePaint(renderer, drawn);
  }
  const ScopedRenderClip clip(renderer, drawn);
  backend_->DrawString(renderer, texture_cache_, x, y, color, text);
}

void TextRenderer::DrawRuns(SDL_Renderer* renderer, const TextRun* runs,
                            std::size_t count) const {
  if (renderer == nullptr || runs == nullptr || count == 0) {
    return;
  }
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    for (std::size_t i = 0; i < count; ++i) {
      recorder->Text(renderer, DrawRecorder::Op::Text,
                     {.x = runs[i].x,
                      .y = runs[i].y,
                      .width = MeasureWidth(runs[i].text),
                      .color = runs[i].color,
                      .text = runs[i].text});
    }
    return;
  }
  ValidateCaches();
  NoteRuns(renderer, runs, count);
  backend_->DrawRuns(renderer, texture_cache_, runs, count);
}

void TextRenderer::DrawEphemeralRuns(SDL_Renderer* renderer, const TextRun* runs,
                                     std::size_t count) const {
  if (renderer == nullptr || runs == nullptr || count == 0) {
    return;
  }
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    for (std::size_t i = 0; i < count; ++i) {
      recorder->Text(renderer, DrawRecorder::Op::Text,
                     {.x = runs[i].x,
                      .y = runs[i].y,
                      .width = MeasureWidth(runs[i].text),
                      .color = runs[i].color,
                      .text = runs[i].text});
    }
    return;
  }
  ValidateCaches();
  NoteRuns(renderer, runs, count);
  backend_->DrawEphemeralRuns(renderer, texture_cache_, runs, count);
}

void TextRenderer::DrawStringOn(SDL_Renderer* renderer,
                                float x,
                                float y,
                                SDL_Color color,
                                SDL_Color background,
                                std::string_view text) const {
  if (renderer == nullptr || text.empty()) {
    return;
  }
  if (DrawRecorder* recorder = ActiveDrawRecorder()) [[unlikely]] {
    recorder->Text(renderer, DrawRecorder::Op::TextOn,
                   {.x = x,
                    .y = y,
                    .width = MeasureWidth(text),
                    .color = color,
                    .background = background,
                    .text = text});
    return;
  }
  ValidateCaches();
  if (PaintOverrunRecordingEnabled()) {
    NotePaint(renderer, SDL_FRect{x, y, MeasureWidth(text), LineHeight()});
  }
  backend_->DrawStringOn(renderer, texture_cache_, x, y, color, background, text);
}

void TextRenderer::ValidateCaches() const {
  if (width_cache_backend_ != backend_.get() ||
      width_cache_scale_epoch_ != pool_->ScaleEpoch()) {
    ClearCaches();
  }
}

void TextRenderer::ClearCaches() const {
  width_cache_.clear();
  width_cache_order_.clear();
  texture_cache_.Clear();
  width_cache_backend_ = backend_.get();
  width_cache_scale_epoch_ = pool_->ScaleEpoch();
  ++metrics_generation_;
}

void TextRenderer::RememberMeasuredWidth(std::string text, float width) const {
  auto [it, inserted] = width_cache_.emplace(std::move(text), width);
  if (!inserted) {
    it->second = width;
    return;
  }

  width_cache_order_.push_back(std::string_view(it->first));
  while (width_cache_order_.size() > kWidthCacheCapacity) {
    if (auto evict_it = width_cache_.find(width_cache_order_.front());
        evict_it != width_cache_.end()) {
      width_cache_.erase(evict_it);
    }
    width_cache_order_.pop_front();
  }
}

}
