#include "TestSupport.h"

#include "workspace/persistence/PersistedRecordDump.h"
#include "persistence/PersistedRecordWriter.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

void TestPersistedRecordDumpPrintsHeaderRecordsAndDecodedSummary() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path path = temp_dir.path() / "state" / "user.config";

  microide::workspace::PersistedUserConfigState user{
      .ui_scale = 1.75f,
      .settings = {{"theme", "sunrise"}},
      .disabled_keybinding_ids = {"terminal.focus"},
      .disabled_plugin_ids = {},
  };

  std::vector<std::byte> body;
  Expect(microide::workspace::EncodeUserConfigRecord(user, &body),
         "encode user config should succeed");
  Expect(microide::persistence::PersistedRecordWriter::WriteFile(path, body, 1u),
         "write persisted user config should succeed");

  std::string output;
  std::string error;
  Expect(microide::persistence::DumpPersistedRecordFile(path, &output, &error),
         "dump-state should succeed for a valid persisted file");
  Expect(error.empty(), "dump-state error should be empty on success");
  Expect(output.find("capability_flags: 1") != std::string::npos,
         "dump-state should print capability flags");
  Expect(output.find("record[0].tag:") != std::string::npos,
         "dump-state should list decoded record tags");
  Expect(output.find("decoded.user_config.ui_scale: 1.75") != std::string::npos,
         "dump-state should print decoded summary values");
  Expect(output.find("decoded.user_config.settings_count: 1") != std::string::npos,
         "dump-state should print decoded settings counts");
}

void TestPersistedRecordDumpDecodesDebugStateAndRecents() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path path = temp_dir.path() / "record";
  const auto dump = [&](const std::vector<std::byte>& body, std::uint32_t kind) {
    Expect(microide::persistence::PersistedRecordWriter::WriteFile(path, body, kind), "the record is written");
    std::string output;
    std::string error;
    Expect(microide::persistence::DumpPersistedRecordFile(path, &output, &error), "it is dumped: " + error);
    return output;
  };
  microide::workspace::PersistedDebugState debug;
  debug.files.push_back({.path = "/p/a.py", .breakpoints = {{.line = 3}, {.line = 5}}});
  debug.launch_configs.push_back({.name = "Attach", .type = "debugpy"});
  debug.watch_expressions = {"a", "b", "c"};
  std::vector<std::byte> body;
  Expect(microide::workspace::EncodeDebugStateRecord(debug, &body), "debug state encodes");
  const std::string debug_dump = dump(body, 5u);
  for (const char* line : {"decoded.debug_state.breakpoint_count: 2\n", "decoded.debug_state.launch_config[0]: Attach\n",
                           "decoded.debug_state.watch_expression_count: 3\n"}) {
    Expect(debug_dump.find(line) != std::string::npos, std::string("the dump has ") + line + debug_dump);
  }
  const microide::workspace::PersistedMruState recents{
      .recent_project_roots = {"/p", "/q"}, .recent_files = {{"/p/a.py", "/p"}}};
  body.clear();
  Expect(microide::workspace::EncodeMruRecord(recents, &body), "recents encode");
  const std::string recents_dump = dump(body, 6u);
  for (const char* line : {"decoded.recents.project_count: 2\n", "decoded.recents.file_count: 1\n"}) {
    Expect(recents_dump.find(line) != std::string::npos, std::string("the dump has ") + line + recents_dump);
  }
}

void TestPersistedRecordDumpReportsNotFoundError() {
  TemporaryDirectory temp_dir;
  std::string output;
  std::string error;
  const bool ok = microide::persistence::DumpPersistedRecordFile(
      temp_dir.path() / "missing.state", &output, &error);
  Expect(!ok, "dump-state should fail on missing files");
  Expect(error == "not_found", "dump-state should return a stable not_found error");
}

}

void RegisterPersistedRecordDumpTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PersistedRecordDump/DecodesDebugStateAndRecents",
          TestPersistedRecordDumpDecodesDebugStateAndRecents);
  AddTest(tests, "PersistedRecordDump/PrintsHeaderRecordsAndDecodedSummary",
          TestPersistedRecordDumpPrintsHeaderRecordsAndDecodedSummary);
  AddTest(tests, "PersistedRecordDump/ReportsNotFoundError",
          TestPersistedRecordDumpReportsNotFoundError);
}

}
