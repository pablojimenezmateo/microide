#include "terminal/ProgramStatus.h"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

#include "terminal/TerminalBase64.h"
#include "util/Parse.h"
#include "util/StringUtil.h"

namespace microide::terminal {

namespace {

constexpr std::array<std::string_view, kProgramStateCount> kStateNames = {"idle", "working", "done", "blocked",
                                                                          "error"};
constexpr std::array<std::string_view, kProgramBlockKindCount> kKindNames = {"", "permission", "question", "auth"};

bool IsBlank(char c) { return c == ' ' || c == '\t'; }

std::string_view Trim(std::string_view text) {
  while (!text.empty() && IsBlank(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && IsBlank(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

bool IsKey(std::string_view key) {
  return !key.empty() && std::all_of(key.begin(), key.end(), [](char c) { return c >= 'a' && c <= 'z'; });
}

bool IsValueChar(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
         c == ',' || c == '+' || c == '/' || c == '=' || c == '-';
}

bool IsNameChar(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
         c == '+' || c == '-';
}

bool IsName(std::string_view text, std::size_t max_bytes) {
  return !text.empty() && text.size() <= max_bytes && std::all_of(text.begin(), text.end(), IsNameChar);
}

std::optional<ProgramState> StateFromName(std::string_view name) {
  for (std::size_t i = 0; i < kStateNames.size(); ++i) {
    if (kStateNames[i] == name) {
      return static_cast<ProgramState>(i);
    }
  }
  return std::nullopt;
}

ProgramBlockKind KindFromName(std::string_view name) {
  for (std::size_t i = 1; i < kKindNames.size(); ++i) {
    if (kKindNames[i] == name) {
      return static_cast<ProgramBlockKind>(i);
    }
  }
  return ProgramBlockKind::None;
}

std::uint8_t ProgressFromValue(std::string_view value) {
  if (value.empty() || value.size() > 3 ||
      !std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    return kProgramProgressUnknown;
  }
  const std::optional<std::int64_t> parsed = util::ParseInt64(value);
  return parsed.has_value() && *parsed <= 100 ? static_cast<std::uint8_t>(*parsed) : kProgramProgressUnknown;
}

std::optional<std::string> DecodeText(std::string_view encoded, std::size_t max_encoded, std::size_t max_decoded) {
  if (encoded.size() > max_encoded || encoded.size() % 4 == 1) {
    return std::nullopt;
  }
  std::string padded(encoded);
  padded.append((4 - padded.size() % 4) % 4, '=');
  std::optional<std::string> decoded = DecodeBase64(padded);
  if (!decoded.has_value() || !IsProgramStatusText(*decoded, max_decoded)) {
    return std::nullopt;
  }
  return decoded;
}

struct Fields {
  std::optional<std::string_view> state;
  std::optional<std::string_view> id;
  std::optional<std::string_view> kind;
  std::optional<std::string_view> progress;
  std::optional<std::string_view> app;
  std::optional<std::string_view> title;
  std::optional<std::string_view> msg;
};

std::optional<Fields> CollectFields(std::string_view payload) {
  Fields fields;
  while (true) {
    const std::size_t colon = payload.find(':');
    const std::string_view pair = payload.substr(0, colon);
    if (const std::size_t equals = pair.find('='); equals != std::string_view::npos) {
      const std::string_view key = Trim(pair.substr(0, equals));
      const std::string_view value = Trim(pair.substr(equals + 1));
      if (key.size() > ProgramStatusLimits::kKeyBytes) {
        return std::nullopt;
      }
      if (IsKey(key) && std::all_of(value.begin(), value.end(), IsValueChar)) {
        std::optional<std::string_view>* slot = key == "state"      ? &fields.state
                                                : key == "id"       ? &fields.id
                                                : key == "kind"     ? &fields.kind
                                                : key == "progress" ? &fields.progress
                                                : key == "app"      ? &fields.app
                                                : key == "title"    ? &fields.title
                                                : key == "msg"      ? &fields.msg
                                                                    : nullptr;
        if (slot != nullptr) {
          *slot = value;
        }
      }
    }
    if (colon == std::string_view::npos) {
      return fields;
    }
    payload.remove_prefix(colon + 1);
  }
}

}

std::string_view ProgramStateName(ProgramState state) { return kStateNames[static_cast<std::size_t>(state)]; }

namespace {

bool IsTransientProgramState(ProgramState state) {
  return state == ProgramState::Working || state == ProgramState::Blocked || state == ProgramState::Idle;
}

}

std::string ProgramStatusTableFault(std::span<const ProgramStatusRecord> records) {
  if (records.size() > ProgramStatusLimits::kRecords) {
    return std::to_string(records.size()) + " records, over the cap of " + std::to_string(ProgramStatusLimits::kRecords);
  }
  for (std::size_t i = 0; i < records.size(); ++i) {
    if (!IsValidProgramStatusRecord(records[i])) {
      return "record \"" + records[i].id + "\" is not a valid report";
    }
    if (i > 0 && !(records[i - 1].id < records[i].id)) {
      return "record \"" + records[i].id + "\" is out of id order";
    }
  }
  return {};
}

bool IsValidProgramStatusId(std::string_view id) {
  if (id.empty()) {
    return true;
  }
  if (id.size() > ProgramStatusLimits::kIdBytes) {
    return false;
  }
  std::size_t depth = 0;
  while (true) {
    const std::size_t slash = id.find('/');
    if (!IsName(id.substr(0, slash), ProgramStatusLimits::kIdSegmentBytes) ||
        ++depth > ProgramStatusLimits::kIdDepth) {
      return false;
    }
    if (slash == std::string_view::npos) {
      return true;
    }
    id.remove_prefix(slash + 1);
  }
}

bool IsValidProgramStatusApp(std::string_view app) { return IsName(app, ProgramStatusLimits::kAppBytes); }

bool IsProgramStatusText(std::string_view text, std::size_t max_bytes) {
  if (text.size() > max_bytes || !util::IsValidUtf8(text)) {
    return false;
  }
  for (std::size_t i = 0; i < text.size(); ++i) {
    const auto byte = static_cast<unsigned char>(text[i]);
    if (byte < 0x20 || byte == 0x7f) {
      return false;
    }
    if (byte == 0xc2 && i + 1 < text.size()) {
      const auto next = static_cast<unsigned char>(text[i + 1]);
      if (next >= 0x80 && next <= 0x9f) {
        return false;
      }
    }
  }
  return true;
}

bool IsValidProgramStatusRecord(const ProgramStatusRecord& record) {
  return static_cast<std::uint8_t>(record.state) < kProgramStateCount &&
         static_cast<std::uint8_t>(record.kind) < kProgramBlockKindCount &&
         (record.progress <= 100 || record.progress == kProgramProgressUnknown) &&
         IsValidProgramStatusId(record.id) && (record.app.empty() || IsValidProgramStatusApp(record.app)) &&
         IsProgramStatusText(record.title, ProgramStatusLimits::kTitleBytes) &&
         IsProgramStatusText(record.msg, ProgramStatusLimits::kMsgBytes);
}

namespace {

bool IsProgramStatusDescendant(std::string_view id, std::string_view ancestor) {
  if (ancestor.empty()) {
    return !id.empty();
  }
  return id.size() > ancestor.size() && id.starts_with(ancestor) && id[ancestor.size()] == '/';
}

}

ProgramStatusCommand ParseProgramStatus(std::string_view payload) {
  if (payload.size() > ProgramStatusLimits::kPayloadBytes) {
    return ProgramStatusIgnored{};
  }
  if (Trim(payload) == "?") {
    return ProgramStatusQuery{};
  }
  const std::optional<Fields> fields = CollectFields(payload);
  if (!fields.has_value() || !fields->state.has_value()) {
    return ProgramStatusIgnored{};
  }
  const std::string_view id = fields->id.value_or(std::string_view{});
  if (fields->id.has_value() && (id.empty() || !IsValidProgramStatusId(id))) {
    return ProgramStatusIgnored{};
  }
  if (*fields->state == "clear") {
    return ProgramStatusClear{.id = std::string(id)};
  }
  const std::optional<ProgramState> state = StateFromName(*fields->state);
  if (!state.has_value()) {
    return ProgramStatusIgnored{};
  }
  ProgramStatusRecord record{.id = std::string(id), .state = *state};
  if (fields->app.has_value()) {
    if (fields->app->size() > ProgramStatusLimits::kAppBytes) {
      return ProgramStatusIgnored{};
    }
    if (IsValidProgramStatusApp(*fields->app)) {
      record.app = std::string(*fields->app);
    }
  }
  if (*state == ProgramState::Blocked && fields->kind.has_value()) {
    record.kind = KindFromName(*fields->kind);
  }
  if ((*state == ProgramState::Working || *state == ProgramState::Blocked) && fields->progress.has_value()) {
    record.progress = ProgressFromValue(*fields->progress);
  }
  if (fields->title.has_value()) {
    std::optional<std::string> title = DecodeText(*fields->title, ProgramStatusLimits::kTitleEncodedBytes,
                                                  ProgramStatusLimits::kTitleBytes);
    if (!title.has_value()) {
      return ProgramStatusIgnored{};
    }
    record.title = std::move(*title);
  }
  if (fields->msg.has_value()) {
    std::optional<std::string> msg =
        DecodeText(*fields->msg, ProgramStatusLimits::kMsgEncodedBytes, ProgramStatusLimits::kMsgBytes);
    if (!msg.has_value()) {
      return ProgramStatusIgnored{};
    }
    record.msg = std::move(*msg);
  }
  return record;
}

std::string_view EffectiveProgramApp(std::span<const ProgramStatusRecord> records, std::size_t index) {
  if (index >= records.size()) {
    return {};
  }
  if (!records[index].app.empty()) {
    return records[index].app;
  }
  std::string_view id = records[index].id;
  while (!id.empty()) {
    const std::size_t slash = id.rfind('/');
    id = slash == std::string_view::npos ? std::string_view{} : id.substr(0, slash);
    const auto it = std::lower_bound(records.begin(), records.end(), id,
                                     [](const ProgramStatusRecord& record, std::string_view key) {
                                       return record.id < key;
                                     });
    if (it != records.end() && it->id == id && !it->app.empty()) {
      return it->app;
    }
  }
  return {};
}

void ProgramStatusTable::Report(ProgramStatusRecord record) {
  record.serial = next_serial_++;
  const auto by_id = [](const ProgramStatusRecord& existing, std::string_view key) { return existing.id < key; };
  auto it = std::lower_bound(records_.begin(), records_.end(), std::string_view(record.id), by_id);
  if (it != records_.end() && it->id == record.id) {
    *it = std::move(record);
    Changed();
    return;
  }
  if (records_.size() >= ProgramStatusLimits::kRecords) {
    records_.erase(std::min_element(records_.begin(), records_.end(),
                                    [](const ProgramStatusRecord& a, const ProgramStatusRecord& b) {
                                      return a.serial < b.serial;
                                    }));
    it = std::lower_bound(records_.begin(), records_.end(), std::string_view(record.id), by_id);
  }
  records_.insert(it, std::move(record));
  Changed();
}

bool ProgramStatusTable::Clear(std::string_view id) {
  const std::size_t erased = std::erase_if(records_, [id](const ProgramStatusRecord& record) {
    return record.id == id || IsProgramStatusDescendant(record.id, id);
  });
  if (erased == 0) {
    return false;
  }
  Changed();
  return true;
}

bool ProgramStatusTable::DropTransient() {
  const std::size_t erased = std::erase_if(
      records_, [](const ProgramStatusRecord& record) { return IsTransientProgramState(record.state); });
  if (erased == 0) {
    return false;
  }
  Changed();
  return true;
}

bool ProgramStatusTable::Reset() {
  if (records_.empty()) {
    return false;
  }
  records_.clear();
  Changed();
  return true;
}

void ProgramStatusTable::Replace(std::vector<ProgramStatusRecord> records) {
  std::erase_if(records, [](const ProgramStatusRecord& record) { return !IsValidProgramStatusRecord(record); });
  std::sort(records.begin(), records.end(),
            [](const ProgramStatusRecord& a, const ProgramStatusRecord& b) { return a.id < b.id; });
  records.erase(std::unique(records.begin(), records.end(),
                            [](const ProgramStatusRecord& a, const ProgramStatusRecord& b) { return a.id == b.id; }),
                records.end());
  if (records.size() > ProgramStatusLimits::kRecords) {
    records.resize(ProgramStatusLimits::kRecords);
  }
  for (const ProgramStatusRecord& record : records) {
    next_serial_ = std::max(next_serial_, record.serial + 1);
  }
  if (records == records_) {
    return;
  }
  records_ = std::move(records);
  Changed();
}

std::string_view ProgramStatusTable::EffectiveApp(std::size_t index) const {
  return EffectiveProgramApp(records_, index);
}

std::string_view ProgramStatusChannel::Handle(std::string_view payload) {
  ProgramStatusCommand parsed = ParseProgramStatus(payload);
  if (std::holds_alternative<ProgramStatusQuery>(parsed)) {
    return kProgramStatusQueryReply;
  }
  if (ProgramStatusRecord* record = std::get_if<ProgramStatusRecord>(&parsed); record != nullptr) {
    table_.Report(std::move(*record));
    Publish();
  } else if (const ProgramStatusClear* clear = std::get_if<ProgramStatusClear>(&parsed);
             clear != nullptr && table_.Clear(clear->id)) {
    Publish();
  }
  return {};
}

void ProgramStatusChannel::DropTransient() {
  if (table_.DropTransient()) {
    Publish();
  }
}

void ProgramStatusChannel::Reset() {
  if (table_.Reset()) {
    Publish();
  }
}

void ProgramStatusChannel::Replace(std::optional<std::vector<ProgramStatusRecord>> records) {
  if (!records.has_value()) {
    return;
  }
  table_.Replace(std::move(*records));
  Publish();
}

std::optional<std::vector<ProgramStatusRecord>> ProgramStatusChannel::ChangedSince(std::uint64_t known,
                                                                                   std::uint64_t& current) const {
  current = table_.generation();
  if (current == known) {
    return std::nullopt;
  }
  return std::vector<ProgramStatusRecord>(table_.records().begin(), table_.records().end());
}

}
