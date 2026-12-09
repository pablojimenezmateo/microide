#include "TestSupport.h"

#include "persistence/PersistedRecordLog.h"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using persistence::PersistedLogRead;
using persistence::PersistedRecordLog;

std::span<const std::byte> Bytes(std::string_view text) {
  return {reinterpret_cast<const std::byte*>(text.data()), text.size()};
}

std::vector<std::string> Texts(const PersistedLogRead& read) {
  std::vector<std::string> out;
  for (const std::vector<std::byte>& record : read.records) {
    out.emplace_back(reinterpret_cast<const char*>(record.data()), record.size());
  }
  return out;
}

void TestPersistedRecordLogReadsRecordsInOrder() {
  TemporaryDirectory temp;
  const std::filesystem::path log = temp.path() / "state.log";
  Expect(PersistedRecordLog::Append(log, Bytes("first")), "the first record is appended");
  const std::uintmax_t after_first = std::filesystem::file_size(log);
  Expect(PersistedRecordLog::Append(log, Bytes("")), "an empty record is a record");
  Expect(PersistedRecordLog::Append(log, Bytes("third")), "the third record is appended");
  Expect(std::filesystem::file_size(log) - after_first ==
             PersistedRecordLog::FramedBytes(0) + PersistedRecordLog::FramedBytes(5),
         "each record costs its frame and its bytes, the header only once");
  const PersistedLogRead read = PersistedRecordLog::Read(log);
  Expect(read.found && !read.torn && read.intact_bytes == std::filesystem::file_size(log),
         "the whole log is intact");
  Expect(Texts(read) == std::vector<std::string>{"first", "", "third"}, "every record, in order");
}

void TestPersistedRecordLogATornTailKeepsWhatCameBefore() {
  TemporaryDirectory temp;
  const std::filesystem::path log = temp.path() / "state.log";
  Expect(PersistedRecordLog::Append(log, Bytes("kept")), "appended");
  const std::uintmax_t intact = std::filesystem::file_size(log);
  Expect(PersistedRecordLog::Append(log, Bytes("cut short by a power cut")), "appended");
  std::filesystem::resize_file(log, std::filesystem::file_size(log) - 3);
  const PersistedLogRead read = PersistedRecordLog::Read(log);
  Expect(read.found && read.torn, "the cut record is reported");
  Expect(Texts(read) == std::vector<std::string>{"kept"} && read.intact_bytes == intact,
         "and the records before it are kept");
}

void TestPersistedRecordLogARecordThatFailsItsChecksumEndsTheLog() {
  TemporaryDirectory temp;
  const std::filesystem::path log = temp.path() / "state.log";
  Expect(PersistedRecordLog::Append(log, Bytes("good")), "appended");
  Expect(PersistedRecordLog::Append(log, Bytes("flipped")), "appended");
  Expect(PersistedRecordLog::Append(log, Bytes("after")), "appended");
  std::string bytes = ReadFile(log);
  const std::size_t flipped = bytes.find("flipped");
  bytes[flipped] = 'F';
  WriteFile(log, bytes);
  const PersistedLogRead read = PersistedRecordLog::Read(log);
  Expect(read.torn && Texts(read) == std::vector<std::string>{"good"},
         "nothing from the damaged record on: a later delta on a lost one is not the state either");
}

void TestPersistedRecordLogMissingAndForeignFiles() {
  TemporaryDirectory temp;
  const PersistedLogRead missing = PersistedRecordLog::Read(temp.path() / "none");
  Expect(!missing.found && !missing.torn && missing.records.empty(), "no log is an empty log");
  WriteFile(temp.path() / "foreign", "not a log at all");
  const PersistedLogRead foreign = PersistedRecordLog::Read(temp.path() / "foreign");
  Expect(foreign.found && foreign.torn && foreign.records.empty(), "a file without the header is damage");
  WriteFile(temp.path() / "empty", "");
  const PersistedLogRead empty = PersistedRecordLog::Read(temp.path() / "empty");
  Expect(empty.found && !empty.torn && empty.records.empty(), "an empty file is an empty log");
}

}

void RegisterPersistedRecordLogTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PersistedRecordLog/ReadsRecordsInOrder", TestPersistedRecordLogReadsRecordsInOrder);
  AddTest(tests, "PersistedRecordLog/ATornTailKeepsWhatCameBefore",
          TestPersistedRecordLogATornTailKeepsWhatCameBefore);
  AddTest(tests, "PersistedRecordLog/ARecordThatFailsItsChecksumEndsTheLog",
          TestPersistedRecordLogARecordThatFailsItsChecksumEndsTheLog);
  AddTest(tests, "PersistedRecordLog/MissingAndForeignFiles", TestPersistedRecordLogMissingAndForeignFiles);
}

}
