#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace microide::terminal {

enum class ProgramState : std::uint8_t { Idle, Working, Done, Blocked, Error };
inline constexpr std::uint8_t kProgramStateCount = 5;

enum class ProgramBlockKind : std::uint8_t { None, Permission, Question, Auth };
inline constexpr std::uint8_t kProgramBlockKindCount = 4;

inline constexpr std::uint8_t kProgramProgressUnknown = 0xff;

struct ProgramStatusLimits {
  static constexpr std::size_t kSequenceBytes = 4096;
  static constexpr std::size_t kPayloadBytes = kSequenceBytes - 9;
  static constexpr std::size_t kKeyBytes = 16;
  static constexpr std::size_t kMsgEncodedBytes = 2732;
  static constexpr std::size_t kMsgBytes = 2048;
  static constexpr std::size_t kTitleEncodedBytes = 256;
  static constexpr std::size_t kTitleBytes = 192;
  static constexpr std::size_t kAppBytes = 32;
  static constexpr std::size_t kIdBytes = 128;
  static constexpr std::size_t kIdSegmentBytes = 32;
  static constexpr std::size_t kIdDepth = 8;
  static constexpr std::size_t kRecords = 256;
};

struct ProgramStatusRecord {
  std::string id;
  ProgramState state = ProgramState::Idle;
  ProgramBlockKind kind = ProgramBlockKind::None;
  std::uint8_t progress = kProgramProgressUnknown;
  std::string app;
  std::string title;
  std::string msg;
  std::uint64_t serial = 0;

  bool operator==(const ProgramStatusRecord&) const = default;
};

struct ProgramStatusIgnored {
  bool operator==(const ProgramStatusIgnored&) const = default;
};
struct ProgramStatusQuery {
  bool operator==(const ProgramStatusQuery&) const = default;
};
struct ProgramStatusClear {
  std::string id;
  bool operator==(const ProgramStatusClear&) const = default;
};
using ProgramStatusCommand =
    std::variant<ProgramStatusIgnored, ProgramStatusQuery, ProgramStatusClear, ProgramStatusRecord>;

inline constexpr std::string_view kProgramStatusQueryReply = "\x1b]7501;?\x1b\\";

ProgramStatusCommand ParseProgramStatus(std::string_view payload);

std::string_view ProgramStateName(ProgramState state);
bool IsValidProgramStatusId(std::string_view id);
bool IsValidProgramStatusApp(std::string_view app);
bool IsProgramStatusText(std::string_view text, std::size_t max_bytes);
bool IsValidProgramStatusRecord(const ProgramStatusRecord& record);
std::string ProgramStatusTableFault(std::span<const ProgramStatusRecord> records);

class ProgramStatusTable {
 public:
  void Report(ProgramStatusRecord record);
  bool Clear(std::string_view id);
  bool DropTransient();
  bool Reset();
  void Replace(std::vector<ProgramStatusRecord> records);

  std::span<const ProgramStatusRecord> records() const { return records_; }
  bool empty() const { return records_.empty(); }
  std::uint64_t generation() const { return generation_; }
  std::string_view EffectiveApp(std::size_t index) const;

 private:
  void Changed() { ++generation_; }

  std::vector<ProgramStatusRecord> records_;
  std::uint64_t next_serial_ = 1;
  std::uint64_t generation_ = 0;
};

class ProgramStatusChannel {
 public:
  std::string_view Handle(std::string_view payload);
  void DropTransient();
  void Reset();
  void Replace(std::optional<std::vector<ProgramStatusRecord>> records);
  std::optional<std::vector<ProgramStatusRecord>> ChangedSince(std::uint64_t known, std::uint64_t& current) const;

  const ProgramStatusTable& table() const { return table_; }
  std::uint64_t published_generation() const { return published_.load(std::memory_order_acquire); }

 private:
  void Publish() { published_.store(table_.generation(), std::memory_order_release); }

  ProgramStatusTable table_;
  std::atomic<std::uint64_t> published_{0};
};

std::string_view EffectiveProgramApp(std::span<const ProgramStatusRecord> records, std::size_t index);

}
