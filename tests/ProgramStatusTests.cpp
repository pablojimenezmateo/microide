#include "TestSupport.h"
#include "TerminalSessionTestAccess.h"
#include "support/TerminalHostMirror.h"

#include "platform/ProcessLauncher.h"
#include "terminal/ProgramStatus.h"
#include "terminal/TerminalHostWire.h"
#include "terminal/TerminalSession.h"

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <string_view>
#include <variant>
#include <vector>

namespace microide::tests {
namespace {

using terminal::ParseProgramStatus;
using terminal::ProgramBlockKind;
using terminal::ProgramState;
using terminal::ProgramStatusClear;
using terminal::ProgramStatusCommand;
using terminal::ProgramStatusIgnored;
using terminal::ProgramStatusLimits;
using terminal::ProgramStatusQuery;
using terminal::ProgramStatusRecord;
using terminal::ProgramStatusTable;
using terminal::TerminalSession;

std::string Base64(std::string_view text, bool pad = true) {
  static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  std::size_t i = 0;
  for (; i + 2 < text.size(); i += 3) {
    const unsigned v = (static_cast<unsigned char>(text[i]) << 16) | (static_cast<unsigned char>(text[i + 1]) << 8) |
                       static_cast<unsigned char>(text[i + 2]);
    out += {kAlphabet[(v >> 18) & 63], kAlphabet[(v >> 12) & 63], kAlphabet[(v >> 6) & 63], kAlphabet[v & 63]};
  }
  if (const std::size_t rest = text.size() - i; rest > 0) {
    const unsigned v = (static_cast<unsigned char>(text[i]) << 16) |
                       (rest > 1 ? static_cast<unsigned char>(text[i + 1]) << 8 : 0u);
    out += kAlphabet[(v >> 18) & 63];
    out += kAlphabet[(v >> 12) & 63];
    out += rest > 1 ? kAlphabet[(v >> 6) & 63] : '=';
    out += '=';
    if (!pad) {
      while (out.back() == '=') {
        out.pop_back();
      }
    }
  }
  return out;
}

const ProgramStatusRecord* AsRecord(const ProgramStatusCommand& command) {
  return std::get_if<ProgramStatusRecord>(&command);
}

std::optional<ProgramStatusRecord> RecordOf(std::string_view payload) {
  const ProgramStatusCommand command = ParseProgramStatus(payload);
  const ProgramStatusRecord* record = AsRecord(command);
  return record != nullptr ? std::optional<ProgramStatusRecord>(*record) : std::nullopt;
}

bool Ignored(std::string_view payload) {
  return std::holds_alternative<ProgramStatusIgnored>(ParseProgramStatus(payload));
}

void TestParsesEveryField() {
  const ProgramStatusCommand command = ParseProgramStatus(
      "state=blocked:kind=permission:progress=40:app=terraform:id=deploy/us-east:title=" + Base64("US East") +
      ":msg=" + Base64("Apply 3 to add?", false));
  const ProgramStatusRecord* record = AsRecord(command);
  Expect(record != nullptr, "a full report parses");
  if (record == nullptr) {
    return;
  }
  Expect(record->state == ProgramState::Blocked && record->kind == ProgramBlockKind::Permission,
         "state and kind");
  Expect(record->progress == 40, "progress");
  Expect(record->app == "terraform" && record->id == "deploy/us-east", "app and id");
  Expect(record->title == "US East" && record->msg == "Apply 3 to add?", "base64 title and unpadded msg");
}

void TestQueryAndClear() {
  Expect(std::holds_alternative<ProgramStatusQuery>(ParseProgramStatus("?")), "? is the feature query");
  Expect(ParseProgramStatus("state=clear") == ProgramStatusCommand{ProgramStatusClear{}}, "clear without id");
  Expect(ParseProgramStatus("state=clear:id=a/b") == ProgramStatusCommand{ProgramStatusClear{.id = "a/b"}},
         "clear with an id");
  Expect(Ignored("state=clear:id=a//b"), "clear with an invalid id is ignored, not a clear of everything");
}

void TestMalformedPairsAreSkippedAndBadReportsDropped() {
  const std::optional<ProgramStatusRecord> skipped = RecordOf("junk:state=working: app = cargo :bad key=x:x=a b");
  Expect(skipped.has_value() && skipped->app == "cargo", "pairs without '=' or with bad keys/values are skipped");
  const std::optional<ProgramStatusRecord> repeated = RecordOf("state=idle:state=done:future=1");
  Expect(repeated.has_value() && repeated->state == ProgramState::Done, "the last repeat wins, unknown keys ignored");
  Expect(Ignored("app=x"), "no state");
  Expect(Ignored("state=sleeping"), "unknown state");
  Expect(Ignored("state=done:msg=A"), "invalid base64");
  Expect(Ignored("state=done:msg=A=B="), "padding in the middle");
  const std::optional<ProgramStatusRecord> odd_value = RecordOf("state=done:msg=@@@@");
  Expect(odd_value.has_value() && odd_value->msg.empty(), "a value outside the value set is a skipped pair");
  Expect(Ignored("state=done:msg=" + Base64("line\nbreak")), "a control character in msg");
  Expect(Ignored("state=done:msg=" + Base64("c1 \xc2\x85 next")), "a C1 control in msg");
  Expect(Ignored("state=done:title=" + Base64("\xff\xfe")), "title that is not UTF-8");
  const std::optional<ProgramStatusRecord> kindless = RecordOf("state=working:kind=permission:progress=101");
  Expect(kindless.has_value() && kindless->kind == ProgramBlockKind::None &&
             kindless->progress == terminal::kProgramProgressUnknown,
         "kind only with blocked; progress past 100 is indeterminate");
  const std::optional<ProgramStatusRecord> done = RecordOf("state=done:progress=50");
  Expect(done.has_value() && done->progress == terminal::kProgramProgressUnknown, "progress only while running");
  const std::optional<ProgramStatusRecord> odd_app = RecordOf("state=idle:app=a,b");
  Expect(odd_app.has_value() && odd_app->app.empty(), "an app outside its character set counts as absent");
}

void TestLimitsBothSides() {
  const std::string msg_ok(ProgramStatusLimits::kMsgBytes, 'm');
  Expect(AsRecord(ParseProgramStatus("state=done:msg=" + Base64(msg_ok))) != nullptr, "msg at its limit");
  Expect(Ignored("state=done:msg=" + Base64(msg_ok + "m")), "msg one past its limit");
  const std::string title_ok(ProgramStatusLimits::kTitleBytes, 't');
  Expect(AsRecord(ParseProgramStatus("state=done:title=" + Base64(title_ok))) != nullptr, "title at its limit");
  Expect(Ignored("state=done:title=" + Base64(title_ok + "t")), "title one past its limit");
  const std::string app(ProgramStatusLimits::kAppBytes, 'a');
  Expect(AsRecord(ParseProgramStatus("state=idle:app=" + app)) != nullptr, "app at its limit");
  Expect(Ignored("state=idle:app=" + app + "a"), "app past its limit drops the report");
  const std::string segment(ProgramStatusLimits::kIdSegmentBytes, 's');
  Expect(AsRecord(ParseProgramStatus("state=idle:id=" + segment)) != nullptr, "id segment at its limit");
  Expect(Ignored("state=idle:id=" + segment + "s"), "id segment past its limit");
  std::string deep = "a";
  for (std::size_t depth = 1; depth < ProgramStatusLimits::kIdDepth; ++depth) {
    deep += "/a";
  }
  Expect(AsRecord(ParseProgramStatus("state=idle:id=" + deep)) != nullptr, "id at its depth");
  Expect(Ignored("state=idle:id=" + deep + "/a"), "id past its depth");
  const std::string long_id = segment + "/" + segment + "/" + segment + "/" + segment;
  Expect(long_id.size() > ProgramStatusLimits::kIdBytes && Ignored("state=idle:id=" + long_id),
         "id past its total length");
  const std::string key(ProgramStatusLimits::kKeyBytes, 'k');
  Expect(AsRecord(ParseProgramStatus("state=idle:" + key + "=1")) != nullptr, "an unknown key at the key limit");
  Expect(Ignored("state=idle:" + key + "k=1"), "a key past its limit drops the report");
  Expect(Ignored("state=idle:x=" + std::string(ProgramStatusLimits::kPayloadBytes, 'v')),
         "a sequence past 4096 bytes");
}

void TestTableReplacesClearsAndInherits() {
  ProgramStatusTable table;
  table.Report(ProgramStatusRecord{.id = "deploy", .state = ProgramState::Working, .app = "deploy", .msg = "go"});
  table.Report(ProgramStatusRecord{.id = "deploy/us-east", .state = ProgramState::Working});
  table.Report(ProgramStatusRecord{.id = "deploy/eu-west", .state = ProgramState::Blocked});
  table.Report(ProgramStatusRecord{.id = "deploy-x", .state = ProgramState::Done});
  Expect(table.records().size() == 4, "four records");
  Expect(table.records()[3].id == "deploy/us-east" && EffectiveProgramApp(table.records(), 3) == "deploy",
         "a child inherits app from its parent");
  Expect(EffectiveProgramApp(table.records(), 1).empty(), "a sibling sharing the prefix does not");
  table.Report(ProgramStatusRecord{.id = "deploy", .state = ProgramState::Working});
  Expect(table.records()[0].msg.empty() && table.records()[0].app.empty(), "a report replaces its record whole");
  const std::uint64_t before = table.generation();
  Expect(table.Clear("deploy") && table.records().size() == 1 && table.records()[0].id == "deploy-x",
         "clear removes the record and its descendants, not a sibling sharing the prefix");
  Expect(table.generation() == before + 1, "a clear is one change");
  Expect(!table.Clear("nothing") && table.generation() == before + 1, "clearing nothing changes nothing");
  table.Report(ProgramStatusRecord{.state = ProgramState::Idle, .app = "root"});
  table.Report(ProgramStatusRecord{.id = "a", .state = ProgramState::Error});
  Expect(EffectiveProgramApp(table.records(), 1) == "root", "a top-level record inherits from the root");
  Expect(table.Clear("") && table.empty(), "clear without id removes every record");
}

void TestTableEvictsTheLeastRecentlyUpdated() {
  ProgramStatusTable table;
  for (std::size_t i = 0; i < ProgramStatusLimits::kRecords; ++i) {
    table.Report(ProgramStatusRecord{.id = "r" + std::to_string(i), .state = ProgramState::Working});
  }
  table.Report(ProgramStatusRecord{.id = "r0", .state = ProgramState::Blocked});
  table.Report(ProgramStatusRecord{.id = "new", .state = ProgramState::Idle});
  Expect(table.records().size() == ProgramStatusLimits::kRecords, "the table stays at its cap");
  const auto has = [&](std::string_view id) {
    for (const ProgramStatusRecord& record : table.records()) {
      if (record.id == id) {
        return true;
      }
    }
    return false;
  };
  Expect(has("r0") && has("new") && !has("r1"), "the least recently updated record goes, not the oldest id");
  const std::string fault = ProgramStatusTableFault(table.records());
  Expect(fault.empty(), "the table stays well formed after an eviction: " + fault);
}

void TestDropTransientKeepsResults() {
  ProgramStatusTable table;
  for (const ProgramState state : {ProgramState::Idle, ProgramState::Working, ProgramState::Blocked,
                                   ProgramState::Done, ProgramState::Error}) {
    table.Report(ProgramStatusRecord{.id = std::string(terminal::ProgramStateName(state)), .state = state});
  }
  Expect(table.DropTransient() && table.records().size() == 2, "idle, working and blocked go");
  Expect(table.records()[0].state == ProgramState::Done && table.records()[1].state == ProgramState::Error,
         "done and error stay");
  Expect(!table.DropTransient(), "a second drop changes nothing");
}

std::size_t RecordCount(const TerminalSession& session) { return session.ProgramStatusSnapshot().size(); }

void TestSessionParsesBothTerminatorsAndSplitWrites() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 4, 40);
  const std::uint64_t start = session.ProgramStatusGeneration();
  TerminalSessionTestAccess::AppendOutput(session, "x\x1b]7501;state=working:app=qa\x07y");
  Expect(RecordCount(session) == 1 && session.ProgramStatusGeneration() != start, "a BEL-terminated report");
  TerminalSessionTestAccess::AppendOutput(session, "\x1b]7501;state=bl");
  TerminalSessionTestAccess::AppendOutput(session, "ocked:id=c\x1b");
  TerminalSessionTestAccess::AppendOutput(session, "\\");
  const std::vector<ProgramStatusRecord> records = session.ProgramStatusSnapshot();
  Expect(records.size() == 2 && records[1].state == ProgramState::Blocked, "an ST-terminated report split across reads");
  const std::uint64_t settled = session.ProgramStatusGeneration();
  TerminalSessionTestAccess::AppendOutput(session, "\x1b]7501;state=nope\x07plain output\r\n");
  Expect(session.ProgramStatusGeneration() == settled, "an ignored report and plain output change nothing");
}

void TestSessionAnswersTheQuery() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 4, 40);
  TerminalSessionTestAccess::ClearSentBytes(session);
  TerminalSessionTestAccess::AppendOutput(session, "\x1b]7501;?\x1b\\");
  Expect(TerminalSessionTestAccess::SentBytes(session) == terminal::kProgramStatusQueryReply,
         "the query is answered with OSC 7501 ; ? ST");
}

void TestSessionDropsTransientAtPromptAndAllAtReset() {
  TerminalSession session;
  TerminalSessionTestAccess::Reset(session, 4, 40);
  TerminalSessionTestAccess::AppendOutput(session, "\x1b]7501;state=working\x07\x1b]7501;state=done:id=d\x07");
  TerminalSessionTestAccess::AppendOutput(session, "\x1b]133;A\x07$ ");
  Expect(RecordCount(session) == 1, "a shell prompt (OSC 133 A) drops the running record, keeps done");
  TerminalSessionTestAccess::AppendOutput(session, "\x1b]7501;state=blocked:id=b\x07");
  TerminalSessionTestAccess::AppendOutput(session, "\x1b]133;B\x07");
  Expect(RecordCount(session) == 2, "other OSC 133 marks drop nothing");
  TerminalSessionTestAccess::AppendOutput(session, "\x1b" "c");
  Expect(RecordCount(session) == 0, "RIS removes every record");
}

void TestALocalProgramExitingDropsItsRunningRecords() {
  const std::filesystem::path dir = std::filesystem::temp_directory_path();
  TerminalSession session;
  Expect(session.Start(platform::LocalProcessLauncher(), dir,
                       "printf '\\033]7501;state=working\\007\\033]7501;state=done:id=d\\007'; sleep 0.3", "sh"),
         "the program starts");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (session.running() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const std::vector<ProgramStatusRecord> records = session.ProgramStatusSnapshot();
  Expect(!session.running(), "the program exits");
  Expect(records.size() == 1 && records[0].state == ProgramState::Done,
         "its working record ended with it and its result stayed");
  session.Stop();
}

void TestHostCarriesTheTableOncePerChange() {
  Mirror mirror(4, 30);
  mirror.Write("\x1b]7501;state=blocked:kind=question:app=agent:msg=" + Base64("Continue?") + "\x07");
  Expect(mirror.Sync(), "the frame applies");
  Expect(mirror.frame.program_status.has_value(), "the frame after a report carries the table");
  std::vector<ProgramStatusRecord> mirrored = mirror.client.ProgramStatusSnapshot();
  Expect(mirrored.size() == 1 && mirrored[0].kind == ProgramBlockKind::Question && mirrored[0].msg == "Continue?",
         "the client mirrors the record");
  mirror.Write("more output");
  Expect(mirror.Sync(), "the next frame applies");
  Expect(!mirror.frame.program_status.has_value(), "an unchanged table is not sent again");
  mirror.builder.Reset();
  Expect(mirror.Sync(), "a fresh client's frame applies");
  Expect(mirror.frame.program_status.has_value(), "a new client gets the table on attach");
  mirror.Write("\x1b]7501;state=clear\x07");
  Expect(mirror.Sync(), "the clearing frame applies");
  Expect(mirror.frame.program_status.has_value() && mirror.client.ProgramStatusSnapshot().empty(),
         "a clear reaches the client as an empty table");
}

void TestEachClientIsSentTheTableItLacks() {
  Mirror mirror(4, 30);
  mirror.Write("\x1b]7501;state=working:app=agent\x07");
  Expect(mirror.Sync() && mirror.frame.program_status.has_value(), "the first client is sent the table");
  terminal::TerminalHostFrameBuilder second;
  terminal::TerminalSession::HostCapture capture;
  terminal::TerminalHostFrame frame;
  mirror.host.CaptureForHost(second.capture_from(), second.capture_lines_before_screen(500),
                             second.program_status_generation(), capture);
  second.Build(capture, 1u << 30, frame);
  Expect(frame.program_status.has_value() && frame.program_status->size() == 1,
         "a second client attached later is sent the table the first already holds");
  Expect(mirror.Sync() && !mirror.frame.program_status.has_value(), "and the first is not sent it again");
}

void TestWireRoundTripsAndRefusesBadRecords() {
  terminal::TerminalHostFrame frame;
  frame.program_status = std::vector<ProgramStatusRecord>{
      ProgramStatusRecord{.id = "a", .state = ProgramState::Blocked, .kind = ProgramBlockKind::Auth,
                          .progress = 7, .app = "brew", .title = "t", .msg = "m", .serial = 9}};
  std::string wire;
  terminal::EncodeTerminalHostFrame(wire, frame);
  const auto decoded = terminal::DecodeTerminalHostFrame(wire);
  Expect(decoded.has_value() && decoded->program_status == frame.program_status, "the table round trips");
  frame.program_status->front().msg = "bad\nline";
  wire.clear();
  terminal::EncodeTerminalHostFrame(wire, frame);
  Expect(!terminal::DecodeTerminalHostFrame(wire).has_value(), "a record with a control character is refused");
  frame.program_status->front().msg = "ok";
  frame.program_status->front().state = static_cast<ProgramState>(9);
  wire.clear();
  terminal::EncodeTerminalHostFrame(wire, frame);
  Expect(!terminal::DecodeTerminalHostFrame(wire).has_value(), "an unknown state is refused");
}

}

void RegisterProgramStatusTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ProgramStatus/ParsesEveryField", TestParsesEveryField);
  AddTest(tests, "ProgramStatus/QueryAndClear", TestQueryAndClear);
  AddTest(tests, "ProgramStatus/MalformedPairsAreSkippedAndBadReportsDropped",
          TestMalformedPairsAreSkippedAndBadReportsDropped);
  AddTest(tests, "ProgramStatus/LimitsBothSides", TestLimitsBothSides);
  AddTest(tests, "ProgramStatus/TableReplacesClearsAndInherits", TestTableReplacesClearsAndInherits);
  AddTest(tests, "ProgramStatus/TableEvictsTheLeastRecentlyUpdated", TestTableEvictsTheLeastRecentlyUpdated);
  AddTest(tests, "ProgramStatus/DropTransientKeepsResults", TestDropTransientKeepsResults);
  AddTest(tests, "ProgramStatus/SessionParsesBothTerminatorsAndSplitWrites",
          TestSessionParsesBothTerminatorsAndSplitWrites);
  AddTest(tests, "ProgramStatus/SessionAnswersTheQuery", TestSessionAnswersTheQuery);
  AddTest(tests, "ProgramStatus/SessionDropsTransientAtPromptAndAllAtReset",
          TestSessionDropsTransientAtPromptAndAllAtReset);
  AddTest(tests, "ProgramStatus/ALocalProgramExitingDropsItsRunningRecords",
          TestALocalProgramExitingDropsItsRunningRecords);
  AddTest(tests, "ProgramStatus/HostCarriesTheTableOncePerChange", TestHostCarriesTheTableOncePerChange);
  AddTest(tests, "ProgramStatus/EachClientIsSentTheTableItLacks", TestEachClientIsSentTheTableItLacks);
  AddTest(tests, "ProgramStatus/WireRoundTripsAndRefusesBadRecords", TestWireRoundTripsAndRefusesBadRecords);
}

}
