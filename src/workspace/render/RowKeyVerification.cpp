#include "workspace/render/RowKeyVerification.h"

#include "render/DevicePixelSnap.h"

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <utility>

namespace microide::workspace {

namespace {

constexpr std::size_t kMaxKeptFindings = 64;

bool& EnabledFlag() {
  static bool enabled = false;
  return enabled;
}

std::vector<StaleRowKey>& Findings() {
  static std::vector<StaleRowKey> findings;
  return findings;
}

std::vector<SDL_FRect>& ChangedDraws() {
  static std::vector<SDL_FRect> extents;
  return extents;
}

RowKeyVerificationCounts& Totals() {
  static RowKeyVerificationCounts totals;
  return totals;
}

}

namespace {

bool IsAboutDamage(const StaleRowKey& stale) { return stale.part.starts_with("draws"); }

}

std::string DescribeStaleRowKey(const StaleRowKey& stale) {
  if (IsAboutDamage(stale)) {
    return "surface=" + stale.surface + " " + stale.part;
  }
  return "surface=" + stale.surface + " row=" + std::to_string(stale.row) + " line=" + std::to_string(stale.line) +
         " part=" + stale.part;
}

bool RowKeyVerificationEnabled() { return EnabledFlag(); }

void SetRowKeyVerification(bool enabled) {
  EnabledFlag() = enabled;
  if (!enabled) {
    Findings().clear();
    ChangedDraws().clear();
  }
}

std::vector<StaleRowKey> TakeStaleRowKeys() {
  std::vector<StaleRowKey> taken;
  taken.swap(Findings());
  return taken;
}

std::vector<StaleRowKey> TakeStaleRowKeysOfAFrame(FrameRendered rendered) {
  std::vector<StaleRowKey> taken = TakeStaleRowKeys();
  if (rendered == FrameRendered::Whole) {
    std::erase_if(taken, IsAboutDamage);
  }
  return taken;
}

RowKeyVerificationCounts RowKeyVerificationTotals() { return Totals(); }

namespace {

void Report(std::string_view surface, std::size_t row, std::size_t line, std::string part) {
  if (Findings().size() < kMaxKeptFindings) {
    Findings().push_back(
        StaleRowKey{.surface = std::string(surface), .row = row, .line = line, .part = std::move(part)});
  }
}

}

void CheckRowKeysAgainstRecords(std::string_view surface, std::uint64_t frame, std::span<const std::uint64_t> keys,
                                std::span<const editor::EditorRowRecordFingerprint> records,
                                std::span<const std::size_t> lines, RowKeyHistory& history) {
  const std::size_t rows = std::min(keys.size(), records.size());
  const bool consecutive = history.frame != 0 && history.frame + 1 == frame;
  const std::size_t compared =
      consecutive ? std::min(rows, std::min(history.keys.size(), history.records.size())) : 0;
  for (std::size_t row = 0; row < compared; ++row) {
    ++Totals().rows_checked;
    const bool key_same = keys[row] == history.keys[row];
    const bool record_same = records[row] == history.records[row];
    if (!key_same && record_same) {
      ++Totals().keys_changed_for_nothing;
    }
    if (!key_same || record_same) {
      continue;
    }
    std::string parts;
    for (std::size_t part = 0; part < records[row].parts.size(); ++part) {
      if (records[row].parts[part] != history.records[row].parts[part]) {
        parts += parts.empty() ? "" : "+";
        parts += editor::EditorRowRecordPartName(part);
      }
    }
    Report(surface, row, row < lines.size() ? lines[row] : 0, std::move(parts));
  }
  history.frame = frame;
  history.keys.assign(keys.begin(), keys.begin() + static_cast<std::ptrdiff_t>(rows));
  history.records.assign(records.begin(), records.begin() + static_cast<std::ptrdiff_t>(rows));
}

namespace {

constexpr float kCoverSlack = 0.01f;
constexpr std::size_t kMaxFindingsPerPane = 4;

void Subtract(const SDL_FRect& from, const SDL_FRect& cut, std::vector<SDL_FRect>& out) {
  SDL_FRect inside{};
  if (!SDL_GetRectIntersectionFloat(&from, &cut, &inside)) {
    out.push_back(from);
    return;
  }
  const auto keep = [&out](float x, float y, float w, float h) {
    if (w > kCoverSlack && h > kCoverSlack) {
      out.push_back(SDL_FRect{x, y, w, h});
    }
  };
  keep(from.x, from.y, from.w, inside.y - from.y);
  keep(from.x, inside.y + inside.h, from.w, from.y + from.h - (inside.y + inside.h));
  keep(from.x, inside.y, inside.x - from.x, inside.h);
  keep(inside.x + inside.w, inside.y, from.x + from.w - (inside.x + inside.w), inside.h);
}

std::optional<SDL_FRect> UndamagedPart(const SDL_FRect& extent, std::span<const SDL_FRect> damage) {
  std::vector<SDL_FRect> remaining{extent};
  std::vector<SDL_FRect> next;
  for (const SDL_FRect& rect : damage) {
    next.clear();
    for (const SDL_FRect& piece : remaining) {
      Subtract(piece, rect, next);
    }
    remaining.swap(next);
    if (remaining.empty()) {
      return std::nullopt;
    }
  }
  return remaining.front();
}

std::string DescribeRect(const SDL_FRect& rect) {
  return std::to_string(static_cast<int>(rect.x)) + "," + std::to_string(static_cast<int>(rect.y)) + " " +
         std::to_string(static_cast<int>(rect.w)) + "x" + std::to_string(static_cast<int>(rect.h));
}

}

std::vector<SDL_FRect> DamageAsAFrameClipsIt(std::span<const SDL_FRect> damage, const render::TextClipPadding& padding,
                                             SDL_FPoint device_scale) {
  std::vector<SDL_FRect> clips;
  clips.reserve(damage.size());
  for (const SDL_FRect& rect : damage) {
    const SDL_Rect snapped = render::SnapToDevicePixels(
        SDL_FRect{rect.x - padding.left, rect.y - padding.top, rect.w + padding.left + padding.right,
                  rect.h + padding.top + padding.bottom},
        device_scale);
    clips.push_back(SDL_FRect{static_cast<float>(snapped.x), static_cast<float>(snapped.y),
                              static_cast<float>(snapped.w), static_cast<float>(snapped.h)});
  }
  return clips;
}

void CheckChangedDrawsAreDamaged(std::string_view surface, bool full, std::span<const SDL_FRect> damage,
                                 RecordedPaneDraws& pane) {
  std::stable_sort(pane.draws.begin(), pane.draws.end(),
                   [](const render::RecordedDraw& a, const render::RecordedDraw& b) { return a.hash < b.hash; });
  const bool consecutive = pane.compared_frame != 0 && pane.compared_frame + 1 == pane.frame;
  pane.compared_frame = pane.frame;
  if (consecutive && !full) {
    std::size_t findings = 0;
    const auto a_changed_draw = [&](const render::RecordedDraw& draw, const char* how) {
      ChangedDraws().push_back(draw.extent);
      const std::optional<SDL_FRect> undamaged = UndamagedPart(draw.extent, damage);
      if (undamaged.has_value() && findings < kMaxFindingsPerPane) {
        ++findings;
        Report(surface, 0, 0,
               std::string("draws: ") + how + " at " + DescribeRect(draw.extent) + " outside the frame's damage at " +
                   DescribeRect(*undamaged) + (draw.what.empty() ? "" : " [" + draw.what + "]"));
      }
    };
    std::size_t before = 0;
    std::size_t after = 0;
    while (before < pane.previous.size() || after < pane.draws.size()) {
      ++Totals().rows_checked;
      const bool gone = after == pane.draws.size() ||
                        (before < pane.previous.size() && pane.previous[before].hash < pane.draws[after].hash);
      const bool came = before == pane.previous.size() ||
                        (after < pane.draws.size() && pane.draws[after].hash < pane.previous[before].hash);
      if (gone) {
        a_changed_draw(pane.previous[before++], "no longer drawn");
      } else if (came) {
        a_changed_draw(pane.draws[after++], "newly drawn");
      } else {
        ++before;
        ++after;
      }
    }
  }
  pane.previous.swap(pane.draws);
}

std::span<const SDL_FRect> ChangedDrawsOfTheFrame() { return ChangedDraws(); }

void ForgetChangedDrawsOfTheFrame() { ChangedDraws().clear(); }

bool RowKeyVerificationDescribesDraws() {
  static const bool describes = std::getenv("MICROIDE_DESCRIBE_STALE_KEYS") != nullptr;
  return describes;
}

}
