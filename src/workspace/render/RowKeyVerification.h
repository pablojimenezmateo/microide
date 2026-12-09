#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "editor/EditorRowRecord.h"
#include "render/DrawRecorder.h"
#include "render/TextRendererBackend.h"

namespace microide::workspace {

struct StaleRowKey {
  std::string surface;
  std::size_t row = 0;
  std::size_t line = 0;
  std::string part;
};

std::string DescribeStaleRowKey(const StaleRowKey& stale);

bool RowKeyVerificationEnabled();
void SetRowKeyVerification(bool enabled);
std::vector<StaleRowKey> TakeStaleRowKeys();
enum class FrameRendered { InPart, Whole };
std::vector<StaleRowKey> TakeStaleRowKeysOfAFrame(FrameRendered rendered);

struct RowKeyVerificationCounts {
  std::uint64_t rows_checked = 0;
  std::uint64_t keys_changed_for_nothing = 0;
};
RowKeyVerificationCounts RowKeyVerificationTotals();

struct RowKeyHistory {
  std::uint64_t frame = 0;
  std::vector<std::uint64_t> keys;
  std::vector<editor::EditorRowRecordFingerprint> records;
};

void CheckRowKeysAgainstRecords(std::string_view surface, std::uint64_t frame, std::span<const std::uint64_t> keys,
                                std::span<const editor::EditorRowRecordFingerprint> records,
                                std::span<const std::size_t> lines, RowKeyHistory& history);

struct RecordedPaneDraws {
  std::uint64_t frame = 0;
  std::uint64_t compared_frame = 0;
  std::vector<render::RecordedDraw> draws;
  std::vector<render::RecordedDraw> previous;
};

std::vector<SDL_FRect> DamageAsAFrameClipsIt(std::span<const SDL_FRect> damage, const render::TextClipPadding& padding,
                                             SDL_FPoint device_scale);
void CheckChangedDrawsAreDamaged(std::string_view surface, bool full, std::span<const SDL_FRect> damage,
                                 RecordedPaneDraws& pane);
std::span<const SDL_FRect> ChangedDrawsOfTheFrame();
void ForgetChangedDrawsOfTheFrame();
bool RowKeyVerificationDescribesDraws();

}
