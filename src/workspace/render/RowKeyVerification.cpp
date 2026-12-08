#include "workspace/render/RowKeyVerification.h"

#include <algorithm>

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

RowKeyVerificationCounts& Totals() {
  static RowKeyVerificationCounts totals;
  return totals;
}

}

std::string DescribeStaleRowKey(const StaleRowKey& stale) {
  return "surface=" + stale.surface + " row=" + std::to_string(stale.row) + " line=" + std::to_string(stale.line) +
         " part=" + stale.part;
}

bool RowKeyVerificationEnabled() { return EnabledFlag(); }

void SetRowKeyVerification(bool enabled) {
  EnabledFlag() = enabled;
  if (!enabled) {
    Findings().clear();
  }
}

std::vector<StaleRowKey> TakeStaleRowKeys() {
  std::vector<StaleRowKey> taken;
  taken.swap(Findings());
  return taken;
}

RowKeyVerificationCounts RowKeyVerificationTotals() { return Totals(); }

void CheckRowKeysAgainstRecords(std::string_view surface, std::span<const std::uint64_t> keys,
                                std::span<const editor::EditorRowRecordFingerprint> records,
                                std::span<const std::size_t> lines, RowKeyHistory& history) {
  const std::size_t rows = std::min(keys.size(), records.size());
  const std::size_t compared = std::min(rows, std::min(history.keys.size(), history.records.size()));
  for (std::size_t row = 0; row < compared; ++row) {
    ++Totals().rows_checked;
    const bool key_same = keys[row] == history.keys[row];
    const bool record_same = records[row] == history.records[row];
    if (!key_same && record_same) {
      ++Totals().keys_changed_for_nothing;
    }
    if (!key_same || record_same || Findings().size() >= kMaxKeptFindings) {
      continue;
    }
    std::string parts;
    for (std::size_t part = 0; part < records[row].parts.size(); ++part) {
      if (records[row].parts[part] != history.records[row].parts[part]) {
        parts += parts.empty() ? "" : "+";
        parts += editor::EditorRowRecordPartName(part);
      }
    }
    Findings().push_back(StaleRowKey{.surface = std::string(surface),
                                     .row = row,
                                     .line = row < lines.size() ? lines[row] : 0,
                                     .part = std::move(parts)});
  }
  history.keys.assign(keys.begin(), keys.begin() + static_cast<std::ptrdiff_t>(rows));
  history.records.assign(records.begin(), records.begin() + static_cast<std::ptrdiff_t>(rows));
}

}
