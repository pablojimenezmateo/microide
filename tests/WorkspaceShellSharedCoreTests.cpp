#include "TestSupport.h"

#include "plugin/PluginHost.h"
#include "editor/SingleLineEditor.h"
#include "workspace/actions/WorkspaceActionTypes.h"
#include "workspace/coordinators/WorkspaceCommandLineCoordinator.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"
#include "workspace/registries/WorkspaceMenuRegistry.h"
#include "util/PathMatch.h"
#include "workspace/WorkspacePathUtils.h"
#include "workspace/WorkspaceProjectPresentation.h"
#include "workspace/registries/WorkspaceSidebarRegistry.h"
#include "workspace/shell/WorkspaceShell.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"
#include "workspace/WorkspaceOutputChannels.h"
#include "workspace/WorkspaceOutputReference.h"
#include "workspace/WorkspaceTextSearch.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>
#include <string_view>

namespace microide::tests {
namespace {

using microide::workspace::ActionId;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;
using microide::workspace::ActionSpec;
using microide::workspace::BuildCompareBreadcrumb;
using microide::workspace::BuildEditorBreadcrumbLabel;
using microide::workspace::BuildMergeBreadcrumb;
using microide::workspace::BuildWorkspaceTabTextModel;
using microide::workspace::CollapseWhitespace;
using microide::workspace::CommandCompletionCandidate;
using microide::workspace::CommonPrefix;
using microide::workspace::FindBuiltinSidebarView;
using microide::workspace::FindSidebarView;
using microide::workspace::FindWorkspaceActionByCommand;
using microide::workspace::FindWorkspaceActionSpec;
using microide::workspace::FindWorkspaceMenuSpec;
using microide::workspace::FormatCommandCompletionToken;
using microide::workspace::JoinCommandArguments;
using microide::workspace::JoinShellCommandArguments;
using microide::workspace::IsLspDrivenMenuAction;
using microide::workspace::IsLspMenuActionReady;
using microide::workspace::LspDrivenMenuActionLabel;
using microide::workspace::MenuId;
using microide::workspace::MenuSpec;
using microide::workspace::ParseCommandLine;
using microide::workspace::ParseSidebarViewRequest;
using microide::workspace::ParseUiScaleValue;
using microide::workspace::PathEqualsOrWithin;
using microide::workspace::PersistedEditorTabState;
using microide::workspace::PersistedProjectConfigState;
using microide::workspace::PersistedProjectSessionState;
using microide::workspace::PersistedUserConfigState;
using microide::workspace::PersistedWorkspaceSessionState;
using microide::workspace::QuoteCommandArg;
using microide::util::RelativePathWithin;
using microide::util::ReplacePathPrefix;
using microide::workspace::RelativePathLabel;
using microide::workspace::SidebarViewRequest;
using microide::workspace::SidebarViewSpec;
using microide::workspace::SidebarViews;
using microide::workspace::TreeContextTargetKind;
using microide::workspace::ToLower;
using microide::workspace::WorkspaceCommandNames;
using microide::workspace::WorkspaceMenuSpecs;
using microide::workspace::WorkspaceDocumentedCommandUsages;
using microide::workspace::WorkspaceOutputChannels;
using microide::workspace::WorkspaceShell;
using microide::workspace::WorkspaceTreeContextMenuItems;
using microide::util::DetectLineEnding;
using microide::util::RemoveLastUtf8Codepoint;
using microide::util::ReadTextFile;
using microide::util::SerializeLines;
using microide::util::Utf8ByteOffsetForCodepointCount;
using microide::util::Utf8CodepointCount;
using microide::util::WriteTextFileAtomically;

void TestWorkspaceSharedParseCommandLine() {
  const auto parsed = ParseCommandLine(R"(open "two words" path\ with\ spaces 'tail value')");
  Expect(parsed.tokens.size() == 4, "command line should produce four tokens");
  Expect(parsed.tokens[0].text == "open", "first token should be command name");
  Expect(parsed.tokens[1].text == "two words", "double-quoted token should preserve spaces");
  Expect(parsed.tokens[2].text == "path with spaces", "escaped spaces should be unescaped");
  Expect(parsed.tokens[3].text == "tail value", "single-quoted token should preserve spaces");
  Expect(!parsed.trailing_space, "command line should not end with trailing space");
  Expect(!parsed.dangling_escape, "command line should not end with dangling escape");
  Expect(parsed.open_quote == '\0', "command line should not leave an open quote");
}

void TestWorkspaceSharedParseCommandLineIncompleteState() {
  const auto escaped = ParseCommandLine(R"(open trailing\)");
  Expect(escaped.tokens.size() == 2, "dangling escape command should keep prior tokens");
  Expect(escaped.dangling_escape, "dangling escape should be reported");

  const auto quoted = ParseCommandLine(R"(open "unterminated)");
  Expect(quoted.tokens.size() == 2, "unterminated quote command should keep current token");
  Expect(quoted.open_quote == '"', "unterminated quote should be reported");
}

void TestWorkspaceSharedQuoteCommandArgRoundTripsRandomArguments() {
  std::uint64_t state = 0x5eed5eed5eed5eedULL;
  const auto next = [&](std::size_t bound) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<std::size_t>(state % bound);
  };
  static constexpr const char* kAtoms[] = {"a", "Z", "0", " ", "\t", "\n", "'", "\"", "\\", "\\\\",
                                           "'\\''", "é", "中", "\x01", "/", ":", "-", "_", "."};
  for (int round = 0; round < 500; ++round) {
    std::vector<std::string> args;
    const std::size_t count = next(5);
    for (std::size_t i = 0; i < count; ++i) {
      std::string arg;
      const std::size_t atoms = next(6);
      for (std::size_t j = 0; j < atoms; ++j) {
        arg += kAtoms[next(std::size(kAtoms))];
      }
      args.push_back(std::move(arg));
    }
    std::string line = "cmd";
    for (const std::string& arg : args) {
      line += ' ';
      line += QuoteCommandArg(arg);
    }
    const auto parsed = ParseCommandLine(line);
    bool same = parsed.tokens.size() == args.size() + 1 && parsed.tokens[0].text == "cmd" &&
                parsed.open_quote == '\0' && !parsed.dangling_escape && !parsed.trailing_space;
    for (std::size_t i = 0; same && i < args.size(); ++i) {
      same = parsed.tokens[i + 1].text == args[i];
    }
    if (!same) {
      std::string dump = "quoted line did not parse back to its arguments: <" + line + "> ->";
      for (const auto& token : parsed.tokens) {
        dump += " <" + token.text + ">";
      }
      Expect(false, dump);
      return;
    }
  }
}

void TestWorkspaceSharedParseCommandLineBoundsHugeInput() {
  std::string many;
  for (int i = 0; i < 10000; ++i) {
    many += "t ";
  }
  const auto parsed = ParseCommandLine(many);
  Expect(parsed.tokens.size() <= 4096, "token count is capped");

  const auto huge = ParseCommandLine(std::string(1024 * 1024, 'x'));
  Expect(huge.tokens.size() == 1 && huge.tokens.front().text.size() <= 64 * 1024,
         "an over-long token is truncated to the scanned-length cap");
}

void TestWorkspaceSharedCompletePathIsBounded() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "many";
  std::filesystem::create_directories(root);
  for (int i = 0; i < 2100; ++i) {
    WriteFile(root / ("f" + std::to_string(i) + ".txt"), "x");
  }
  const auto candidates = microide::workspace::CompletePath(root, "", false);
  Expect(candidates.size() <= 2000, "path completion caps the candidate count, got " +
                                        std::to_string(candidates.size()));
  Expect(!candidates.empty(), "path completion still returns candidates up to the cap");
}

void TestWorkspaceSharedCompletePathVanishedDirectoryReturnsEmpty() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "gone";
  const auto candidates =
      microide::workspace::CompletePath(root, "sub/", false);
  Expect(candidates.empty(),
         "completing under a non-existent directory returns empty, not a thrown exception");
}

void TestWorkspaceSharedUiScaleParsing() {
  const auto percent = ParseUiScaleValue("125%");
  Expect(percent.has_value() && *percent == 1.25f, "percent ui scale should parse to ratio");

  const auto whole_number_percent = ParseUiScaleValue("150");
  Expect(whole_number_percent.has_value() && *whole_number_percent == 1.5f,
         "whole-number percent ui scale should parse to ratio");

  const auto invalid = ParseUiScaleValue("abc");
  Expect(!invalid.has_value(), "invalid ui scale should fail");
}

void TestWorkspaceSharedQuoteAndLineEndings() {
  Expect(QuoteCommandArg("plain-token") == "plain-token", "plain token should not be quoted");
  Expect(QuoteCommandArg("two words") == "'two words'", "spaced token should be quoted");
  Expect(QuoteCommandArg("can't") == "'can'\\''t'", "single quote should be shell escaped");

  Expect(DetectLineEnding("a\r\nb\r\n") == microide::editor::TextViewport::LineEnding::CRLF,
         "crlf ending should be detected");
  Expect(DetectLineEnding("a\nb\n") == microide::editor::TextViewport::LineEnding::LF,
         "lf ending should be detected");
  Expect(DetectLineEnding("a\rb\r") == microide::editor::TextViewport::LineEnding::CR,
         "cr ending should be detected");
}

void TestWorkspaceSharedSplitSyntaxLines() {
  const auto lines = microide::util::SplitOnByte("alpha\nbeta\r\n\ngamma\n", '\n');
  Expect(lines.size() == 4, "one record per newline, none after the terminating one");
  Expect(lines[0] == "alpha" && lines[1] == "beta\r" && lines[2].empty() && lines[3] == "gamma",
         "a CR is kept and an empty line is a record");
  Expect(microide::util::SplitOnByte("a\nb\nc", '\n', 2).size() == 2, "the cap bounds the records");
}

void TestWorkspaceSharedSerializeLines() {
  const std::vector<std::string> lines = {"alpha", "beta", "gamma"};
  Expect(SerializeLines(lines, microide::editor::TextViewport::LineEnding::LF) ==
             "alpha\nbeta\ngamma",
         "serialize lines should join LF payloads with line feeds");
  Expect(SerializeLines(lines, microide::editor::TextViewport::LineEnding::CRLF) ==
             "alpha\r\nbeta\r\ngamma",
         "serialize lines should join CRLF payloads with CRLF separators");
  Expect(SerializeLines(lines, microide::editor::TextViewport::LineEnding::CR) ==
             "alpha\rbeta\rgamma",
         "serialize lines should join CR payloads with carriage returns");
  Expect(SerializeLines({}, microide::editor::TextViewport::LineEnding::LF).empty(),
         "serialize lines should keep empty buffers empty");
}

void TestWorkspaceSharedReadFileText() {
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() / "microide-workspace-shared-test";
  std::filesystem::remove_all(temp_root);
  std::filesystem::create_directories(temp_root);
  const std::filesystem::path sample = temp_root / "sample.txt";
  WriteFile(sample, "sample text\n");

  const auto content = ReadTextFile(sample);
  Expect(content.has_value(), "read file text should load existing file");
  Expect(*content == "sample text\n", "read file text content mismatch");

  const auto missing = ReadTextFile(temp_root / "missing.txt");
  Expect(!missing.has_value(), "read file text should fail for missing file");

  std::filesystem::remove_all(temp_root);
}

void TestWorkspaceSharedAtomicTextWrite() {
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() / "microide-workspace-atomic-write-test";
  std::filesystem::remove_all(temp_root);

  const std::filesystem::path nested = temp_root / "state" / "config.txt";
  Expect(WriteTextFileAtomically(nested, "first\n"),
         "atomic text writer should create missing parent directories");
  Expect(ReadFile(nested) == "first\n",
         "atomic text writer should persist the initial payload");

  Expect(WriteTextFileAtomically(nested, "second\n"),
         "atomic text writer should overwrite existing files");
  Expect(ReadFile(nested) == "second\n",
         "atomic text writer should replace prior content");
  Expect(!std::filesystem::exists(nested.string() + ".tmp"),
         "atomic text writer should not leave a sibling temp file behind");

  const microide::util::FileSignature sig = microide::util::StatFileSignature(nested);
  Expect(sig.exists && !sig.error, "signature of a written file should exist without error");
  Expect(sig.size == std::string("second\n").size(),
         "signature size should match the written payload length");
  const microide::util::FileSignature missing =
      microide::util::StatFileSignature(temp_root / "does-not-exist");
  Expect(!missing.exists && !missing.error,
         "signature of an absent file should report absent, not error");

  std::filesystem::remove_all(temp_root);
}

void TestWorkspaceOutputChannelsParseAndCacheContextSnippets() {
  WorkspaceOutputChannels channels;
  channels.AppendLine("build", "Build", "src/main.cpp:12:3");
  channels.AppendLine("build", "Build", " > 12 | int value = 42;");

  const auto* parsed = channels.ParsedEntryAt("build", 1);
  Expect(parsed != nullptr, "output channels should retain parsed metadata for appended rows");
  Expect(parsed->kind == WorkspaceOutputChannels::ParsedEntry::Kind::ContextSnippet,
         "context snippet rows should be identified during append");
  Expect(parsed->prefix == " > 12 | ",
         "context snippet parsing should preserve the gutter prefix");
  Expect(parsed->code == "int value = 42;",
         "context snippet parsing should preserve the code payload");

  const auto* highlighted = channels.HighlightedContextSnippet("build", 1, "/tmp/main.cpp");
  Expect(highlighted != nullptr, "context snippets should lazily build syntax-highlight caches");
  Expect(highlighted->tokens.size() == parsed->code.size(),
         "highlighted context snippets should keep one token per byte");

  channels.Clear("build");
  Expect(channels.ParsedEntryAt("build", 0) == nullptr,
         "clearing a channel should drop cached parsed snippet metadata");
}

void TestWorkspaceOutputChannelsResolvedReferencePathCaches() {
  WorkspaceOutputChannels channels;
  channels.AppendLine("build", "Build", "src/../src/main.cpp:12:3");

  const std::filesystem::path root_a = "/home/proj";
  const std::filesystem::path& resolved =
      channels.ResolvedReferencePath("build", 0, root_a);
  Expect(resolved == std::filesystem::path("/home/proj/src/main.cpp"),
         "a relative reference resolves against the project root and normalizes");
  Expect(&channels.ResolvedReferencePath("build", 0, root_a) == &resolved,
         "an unchanged root reuses the cached resolved path");

  const std::filesystem::path& other =
      channels.ResolvedReferencePath("build", 0, "/other/root");
  Expect(other == std::filesystem::path("/other/root/src/main.cpp"),
         "changing the project root re-resolves the reference");

  Expect(channels.ResolvedReferencePath("build", 99, root_a).empty(),
         "an out-of-range index resolves to an empty path");
}

void TestWorkspaceOutputChannelsAppendKeepsMetadataCacheStable() {
  WorkspaceOutputChannels channels;
  channels.AppendLine("build", "Build", "first");
  const std::vector<WorkspaceOutputChannels::ChannelInfo>& first = channels.Channels();
  Expect(first.size() == 1 && first.front().label == "Build", "one channel with its label");
  const void* cached_data = first.data();

  for (int i = 0; i < 50; ++i) {
    channels.AppendLine("build", "Build", "line");
  }
  const std::vector<WorkspaceOutputChannels::ChannelInfo>& after = channels.Channels();
  Expect(after.data() == cached_data,
         "same-id/label appends must not rebuild the channel-metadata cache");
  Expect(after.size() == 1, "still exactly one channel");

  channels.AppendLine("build", "Build (2 errors)", "line");
  Expect(channels.Channels().front().label == "Build (2 errors)",
         "a changed label still refreshes the channel-metadata cache");
}

void TestDebugConsoleJoinsOutputThatArrivesInPieces() {
  WorkspaceShell shell;
  const std::vector<std::pair<std::string, std::string>> events = {
      {"stdout", "Name: "},      {"stdout", "Ada\r\nsrc/ma"}, {"stdout", "in.c:3:"},
      {"stdout", "1\nfirst\nsec"}, {"stdout", "ond\n\n"},    {"stdout", "half"},
      {"stderr", "oops\n"},      {"stdout", " more\n"},     {"console", "qa-log \"flush\""},
      {"console", "qa-log \"index\""}, {"important", "two\nlines"}, {"stdout", "tail"},
  };
  for (const auto& [category, text] : events) {
    WorkspaceShellTestAccess::AppendDebugConsoleOutput(shell, 7, category, text);
  }
  const std::vector<std::string>* entries = WorkspaceShellTestAccess::OutputChannelEntries(shell, "debug.console.7");
  const std::vector<std::string> expected = {"Name: Ada", "src/main.c:3:1", "first", "second", "", "half", "oops",
                                             " more", "qa-log \"flush\"", "qa-log \"index\"", "two", "lines",
                                             "tail"};
  Expect(entries != nullptr && *entries == expected, [&] {
    std::string got;
    for (const std::string& entry : entries != nullptr ? *entries : std::vector<std::string>{}) {
      got += "[" + entry + "]";
    }
    return "the program's output joins into the lines it printed, a stream joins only its own stream, and "
           "each debugger message is its own line; got " + got;
  });
}

void TestWorkspaceOutputChannelsOpenTailStaysWithinTheLineCap() {
  WorkspaceOutputChannels channels;
  const std::string chunk(64u * 1024u, 'y');
  for (int i = 0; i < 40; ++i) {
    channels.AppendStream("debug.console.1", "Debug", "stdout", chunk);
  }
  channels.AppendStream("debug.console.1", "Debug", "stdout", "\r\nsrc/a.c:1:2\r\n");
  const std::vector<std::string>* entries = channels.Entries("debug.console.1");
  Expect(entries != nullptr && entries->size() == 2, "the long open line and the reference line are two entries");
  Expect(entries->front().size() <= 1024u * 1024u && entries->front().ends_with("[truncated]"),
         "a line grown past the cap one piece at a time is truncated like one appended whole");
  Expect(channels.RetainedBytes("debug.console.1") == entries->front().size() + entries->back().size(),
         "the retained bytes are the lines' bytes, the dropped carriage returns not counted");
  const auto* reference = channels.ParsedEntryAt("debug.console.1", 1);
  Expect(reference != nullptr && reference->kind == WorkspaceOutputChannels::ParsedEntry::Kind::ReferencePath,
         "a closed line is parsed for its reference");
}

void TestWorkspaceOutputChannelsRemoveChannel() {
  WorkspaceOutputChannels channels;
  channels.AppendLine("debug.console.1", "Session 1", "hello");
  channels.AppendLine("debug.console.2", "Session 2", "world");
  Expect(channels.Channels().size() == 2, "two channels exist before removal");

  channels.RemoveChannel("debug.console.1");
  Expect(channels.Entries("debug.console.1") == nullptr,
         "a removed channel's entries are gone");
  Expect(channels.Channels().size() == 1 &&
             channels.Channels().front().id == "debug.console.2",
         "removal drops only the named channel and refreshes the channel list");

  channels.RemoveChannel("debug.console.1");
  Expect(channels.Channels().size() == 1, "removing an unknown channel is a no-op");
}

void TestWorkspaceOutputChannelsCapsEntries() {
  WorkspaceOutputChannels channels;
  constexpr std::size_t kFlood = 200000;
  for (std::size_t i = 0; i < kFlood; ++i) {
    channels.AppendLine("lsp.log", "LSP Log", "line");
  }
  const std::vector<std::string>* entries = channels.Entries("lsp.log");
  Expect(entries != nullptr, "flooded channel still exists");
  Expect(entries->size() <= 125001,
         "output channel entries must be bounded, not grow with a flood");
  Expect(channels.ParsedEntryAt("lsp.log", entries->size() - 1) != nullptr,
         "the newest parsed entry stays indexable after trimming");
}

void TestWorkspaceOutputChannelsCapLargeLineBytes() {
  WorkspaceOutputChannels channels;
  channels.AppendLine("debug.console.1", "Debug", std::string(2u * 1024 * 1024, 'x'));

  const std::vector<std::string>* entries = channels.Entries("debug.console.1");
  Expect(entries != nullptr && entries->size() == 1, "large-line channel should retain one entry");
  Expect(entries->front().size() <= 1024u * 1024u,
         "one huge output line must be truncated before retention");
  Expect(entries->front().find("[truncated]") != std::string::npos,
         "truncated output should carry a visible marker");
}

void TestWorkspaceOutputChannelsCapRetainedBytes() {
  WorkspaceOutputChannels channels;
  constexpr std::size_t kLineBytes = 256u * 1024u;
  for (int i = 0; i < 100; ++i) {
    channels.AppendLine("plugins.log", "Plugin Log", std::string(kLineBytes, 'p'));
  }

  const std::vector<std::string>* entries = channels.Entries("plugins.log");
  Expect(entries != nullptr && !entries->empty(), "byte-capped channel should retain newest rows");
  std::size_t retained = 0;
  for (const std::string& entry : *entries) {
    retained += entry.size();
  }
  Expect(retained <= 20u * 1024u * 1024u,
         "output channel retained bytes must stay near the byte budget");
  Expect(channels.ParsedEntryAt("plugins.log", entries->size() - 1) != nullptr,
         "byte-budget trimming should keep parsed entries in lockstep");
}

void TestWorkspaceOutputReferenceRejectsZeroLineOrColumn() {
  using microide::workspace::ParseOutputReference;

  const auto normal = ParseOutputReference("file.cpp:10:5");
  Expect(normal.has_value(), "a normal 1-based reference should parse");
  Expect(normal->line == 10 && normal->column == 5,
         "parsed reference should carry the 1-based line and column");

  const auto column_one = ParseOutputReference("file.cpp:1:1");
  Expect(column_one.has_value() && column_one->line == 1 && column_one->column == 1,
         "the smallest valid 1-based reference (:1:1) should parse");

  Expect(!ParseOutputReference("file.cpp:1:0").has_value(),
         "a zero column (:1:0) must be rejected as malformed");
  Expect(!ParseOutputReference("file.cpp:0:1").has_value(),
         "a zero line (:0:1) must be rejected as malformed");
}

void TestWorkspaceSharedCommandCompletionHelpers() {
  const std::vector<CommandCompletionCandidate> candidates = {
      {"compare", true},
      {"compact", true},
      {"company", false},
  };
  Expect(CommonPrefix(candidates) == "compa", "common prefix should keep the shared stem");
  Expect(FormatCommandCompletionToken({"two words", true}) == "'two words' ",
         "formatted completion should quote spaced tokens and append a space");
  Expect(JoinCommandArguments({"cmd", "left", "right value"}, 1) == "left right value",
         "joined command arguments should preserve argument order");

  using microide::workspace::CompleteRemoteHostText;
  const std::vector<std::string> hosts = {"worky", "work-gpu", "build-box"};
  Expect(CompleteRemoteHostText("b", hosts) == std::optional<std::string>("build-box:"),
         "one match completes, with the ':' its path follows");
  Expect(CompleteRemoteHostText("wor", hosts) == std::optional<std::string>("work"),
         "several extend to their common prefix");
  Expect(CompleteRemoteHostText("work", hosts) == std::optional<std::string>("worky"),
         "with nothing left to extend, the first match");
  Expect(CompleteRemoteHostText("worky", hosts) == std::optional<std::string>("worky:"),
         "a named host goes on to the path");
  Expect(CompleteRemoteHostText("me@bu", hosts) == std::optional<std::string>("me@build-box:"),
         "a user@ prefix is kept");
  Expect(CompleteRemoteHostText("dev@fa", {"dev@fake-host", "nas"}) ==
             std::optional<std::string>("dev@fake-host:"),
         "a host in use carries its own user and matches whole");
  Expect(!CompleteRemoteHostText("worky:/s", hosts).has_value() &&
             !CompleteRemoteHostText("zz", hosts).has_value() &&
             !CompleteRemoteHostText("w", {}).has_value(),
         "past the ':', no match, or no hosts: nothing");
  Expect(JoinShellCommandArguments({"term", "bash", "-c", "echo hi; sleep 1"}, 1) ==
             "bash -c 'echo hi; sleep 1'",
         "a spaced argument is re-quoted");
  Expect(JoinShellCommandArguments({"ls", "|", "grep", "x"}, 0) == "ls | grep x",
         "operators typed bare stay operators");
  Expect(JoinShellCommandArguments({"echo", "it's", ""}, 0) == "echo 'it'\\''s' ''",
         "a quote inside and an empty argument survive");
}

void TestCommandLineCompletionIncludesPluginCommandsByReference() {
  microide::workspace::ProjectWorkspaceState state;
  std::vector<std::string> colorschemes;
  const std::vector<std::string> plugin_commands = {"zzsampleplugincommand"};

  microide::workspace::CommandLineCoordinator::Operations ops;
  ops.plugin_command_names = [&plugin_commands]() -> const std::vector<std::string>& {
    return plugin_commands;
  };
  ops.sidebar_view_ids = []() { return std::vector<std::string>{}; };
  microide::workspace::CommandLineCoordinator coordinator(state, colorschemes, std::move(ops));

  microide::editor::SingleLineEditor input;
  input.SetText("zzsamplepl");
  coordinator.CompleteInput(input);
  Expect(input.text() == "zzsampleplugincommand ",
         "a unique plugin-command prefix should complete to the full command name");
}

void TestWorkspaceCommandRegistry() {
  const ActionSpec* save = FindWorkspaceActionSpec(ActionId::Save);
  Expect(save != nullptr, "command registry should expose built-in save metadata");
  Expect(save->command_name == "save", "save metadata should preserve the command name");

  const ActionSpec* sidebar_toggle = FindWorkspaceActionByCommand("sidebar-toggle");
  Expect(sidebar_toggle != nullptr, "command registry should resolve actions by command name");
  Expect(sidebar_toggle->id == ActionId::SidebarToggle,
         "command registry should map sidebar-toggle to the toggle action");

  const std::vector<std::string>& command_names = WorkspaceCommandNames();
  Expect(std::find(command_names.begin(), command_names.end(), "project-open") !=
             command_names.end(),
         "command registry should expose project-open completion data");

  Expect(WorkspaceDocumentedCommandUsages() == WorkspaceShell::DocumentedCommandUsages(),
         "workspace shell command docs should delegate to the registry");
}

void TestWorkspaceMenuRegistry() {
  const MenuSpec* view = FindWorkspaceMenuSpec(MenuId::View);
  Expect(view != nullptr, "menu registry should expose the view menu");
  Expect(view->label == "View", "view menu should preserve its label");
  Expect(std::find_if(view->items.begin(), view->items.end(),
                      [](const auto& item) {
                        return item.action == ActionId::Wrap && item.checkable &&
                               item.label.empty();
                      }) != view->items.end(),
         "view menu should expose a checkable word-wrap toggle");

  const auto menus = WorkspaceMenuSpecs();
  Expect(std::find_if(menus.begin(), menus.end(),
                      [](const MenuSpec& spec) { return spec.id == MenuId::SidebarMode; }) !=
             menus.end(),
         "menu registry should keep the sidebar-mode menu");

  const auto root_items = WorkspaceTreeContextMenuItems(TreeContextTargetKind::Root);
  Expect(std::find_if(root_items.begin(), root_items.end(),
                      [](const auto& item) { return item.action == ActionId::ProjectClose; }) ==
             root_items.end(),
         "tree-context registry should not expose close-project on the root (project tab owns it)");

  const auto file_items = WorkspaceTreeContextMenuItems(TreeContextTargetKind::File);
  Expect(std::find_if(file_items.begin(), file_items.end(),
                      [](const auto& item) {
                        return item.action == ActionId::CompareHead ||
                               item.action == ActionId::DeletePath ||
                               item.action == ActionId::CopyAbsolutePath;
                      }) != file_items.end(),
         "tree-context registry should expose file actions");
}

void TestWorkspaceMenuRegistryLspAvailabilityLabels() {
  using Snapshot = microide::workspace::LspClient::ReadinessSnapshot;
  using State = Snapshot::State;

  const Snapshot starting{
      .state = State::Starting,
      .message = {},
      .indexed_count = 0,
  };
  const Snapshot indexing{
      .state = State::Indexing,
      .message = "Indexing workspace",
      .indexed_count = 42,
  };
  const Snapshot ready{
      .state = State::Ready,
      .message = {},
      .indexed_count = 0,
  };
  const Snapshot failed{
      .state = State::Failed,
      .message = "Startup failed",
      .indexed_count = 0,
  };

  Expect(IsLspDrivenMenuAction(ActionId::GoToDefinition) &&
             IsLspDrivenMenuAction(ActionId::FindReferences) &&
             !IsLspDrivenMenuAction(ActionId::Completion),
         "menu registry should only treat definition and references as LSP-gated actions");
  Expect(!IsLspMenuActionReady(starting) && !IsLspMenuActionReady(indexing) &&
             IsLspMenuActionReady(ready) && !IsLspMenuActionReady(failed),
         "menu registry should only enable LSP-driven actions when the client is ready");
  std::string scratch;
  Expect(LspDrivenMenuActionLabel(ActionId::GoToDefinition, "Go to Definition", starting,
                                  scratch) == "Go to Definition (LSP: Starting…)",
         "menu registry should explain starting LSP state in disabled labels");
  Expect(LspDrivenMenuActionLabel(ActionId::FindReferences, "Find References", indexing,
                                  scratch) == "Find References (LSP: Indexing 42…)",
         "menu registry should explain indexing LSP state in disabled labels");
  Expect(LspDrivenMenuActionLabel(ActionId::GoToDefinition, "Go to Definition", ready,
                                  scratch) == "Go to Definition",
         "menu registry should keep the ready label unchanged");
  Expect(LspDrivenMenuActionLabel(ActionId::FindReferences, "Find References", failed,
                                  scratch) == "Find References (LSP: Failed)",
         "menu registry should explain failed LSP state in disabled labels");

  std::string word_scratch;
  Expect(microide::workspace::LspReadinessText(indexing, word_scratch) == "Indexing 42…" &&
             microide::workspace::LspReadinessText(starting, word_scratch) == "Starting…" &&
             microide::workspace::LspReadinessText(ready, word_scratch) == "Ready",
         "readiness text should fold the indexed count in and otherwise be the state word");
}

void TestWorkspaceSidebarRegistry() {
  const SidebarViewSpec* tree = FindBuiltinSidebarView(WorkspaceShell::SidebarMode::Tree);
  Expect(tree != nullptr, "sidebar registry should expose the tree tool");
  Expect(tree->id == "tree" && tree->label == "Files",
         "tree sidebar tool metadata mismatch");

  const SidebarViewSpec* git = FindBuiltinSidebarView("git");
  Expect(git != nullptr && git->mode == WorkspaceShell::SidebarMode::Git,
         "sidebar registry should resolve the git tool by command name");

  microide::plugin::PluginHost plugin_host;
  const auto views = SidebarViews(plugin_host);
  Expect(views.size() == 11, "sidebar registry should expose eleven built-in views");
  Expect(views[0].id == "agents" && views[1].id == "tree" && views[1].label == "Files" &&
             views[2].id == "search" && views[3].id == "git" && views[4].id == "problems" &&
             views[5].id == "tests" && views[6].id == "outline" && views[7].id == "notes" &&
             views[8].id == "host-changes" && views[9].id == "host" && views[10].id == "conflicts",
         "sidebar registry should preserve built-in view declaration ordering");

  const SidebarViewRequest search_request =
      ParseSidebarViewRequest({"search", "lint", "errors"}, plugin_host);
  Expect(search_request.view.has_value() &&
             search_request.view->mode == WorkspaceShell::SidebarMode::Search,
         "sidebar request parser should resolve the search tool");
  Expect(search_request.query == "lint errors",
         "sidebar request parser should join search queries");

  const SidebarViewRequest tree_request =
      ParseSidebarViewRequest({"tree", "plugins"}, plugin_host);
  Expect(tree_request.view.has_value() &&
             tree_request.view->mode == WorkspaceShell::SidebarMode::Tree,
         "sidebar request parser should resolve the tree tool");
  Expect(tree_request.root == std::filesystem::path("plugins"),
         "sidebar request parser should keep explicit tree roots");
}

void TestWorkspaceSharedPathAndCaseHelpers() {
  const auto root = std::filesystem::path("/tmp/project");
  Expect(RelativePathLabel(root, root / "src/main.cpp") == "src/main.cpp",
         "relative path label should shorten paths inside the project");
  Expect(RelativePathLabel(root, std::filesystem::path("/tmp/other/file.txt")) ==
             "/tmp/other/file.txt",
         "relative path label should preserve external paths");
  Expect(ToLower("MiXeD 123") == "mixed 123", "to-lower helper should normalize ASCII letters");
}

void TestWorkspaceSharedPathMutationHelpers() {
  const auto root = std::filesystem::path("/tmp/project");
  const auto nested = root / "src/main.cpp";
  Expect(PathEqualsOrWithin(root, root), "path helper should match identical roots");
  Expect(PathEqualsOrWithin(nested, root), "path helper should detect nested paths");
  Expect(!PathEqualsOrWithin(std::filesystem::path("/tmp/other/file.cpp"), root),
         "path helper should reject unrelated paths");

  Expect(!PathEqualsOrWithin(std::filesystem::path{}, root),
         "empty candidate should never be within a root");
  Expect(!PathEqualsOrWithin(nested, std::filesystem::path{}),
         "empty root should never contain a candidate");
  Expect(PathEqualsOrWithin(root / "src/./main.cpp", root),
         "unnormalized nested paths should still be detected");
  Expect(!PathEqualsOrWithin(root / "../sibling/file.cpp", root),
         "a candidate escaping the root via .. should be rejected");
  Expect(PathEqualsOrWithin(std::filesystem::path("a/b/c.cpp"), std::filesystem::path("a/b")),
         "relative (non-absolute) paths should resolve lexically without cwd");

  {
    using microide::util::NormalizedPathEqualsOrWithin;
    const auto same = [](const std::filesystem::path& c, const std::filesystem::path& r) {
      return NormalizedPathEqualsOrWithin(c, r) == PathEqualsOrWithin(c, r);
    };
    Expect(NormalizedPathEqualsOrWithin(nested, root), "normalized variant detects nesting");
    Expect(NormalizedPathEqualsOrWithin(root, root), "normalized variant matches the root");
    Expect(!NormalizedPathEqualsOrWithin(std::filesystem::path("/tmp/projectile/x.cpp"), root),
           "a sibling sharing a string prefix must not count as nested");
    Expect(same(std::filesystem::path("/tmp/projectile/x.cpp"), root), "sibling-prefix agrees");
    Expect(same(nested, root), "nested agrees");
    Expect(same(root, root), "identity agrees");
    Expect(same(std::filesystem::path("/tmp"), root), "parent-of-root agrees");
    Expect(same(std::filesystem::path{}, root), "empty candidate agrees");
    Expect(same(nested, std::filesystem::path{}), "empty root agrees");
    Expect(same(std::filesystem::path("a/b/c.cpp"), std::filesystem::path("a/b")),
           "relative nesting agrees");
    Expect(same(std::filesystem::path("a/b/c.cpp"), std::filesystem::path(".")),
           "a '.' root agrees for a relative member");
    Expect(same(std::filesystem::path("../out/x"), std::filesystem::path(".")),
           "a '.' root agrees for a path climbing out");
    Expect(same(std::filesystem::path("/abs/x"), std::filesystem::path(".")),
           "a '.' root agrees for an absolute path");
    Expect(NormalizedPathEqualsOrWithin(std::filesystem::path("/tmp/x"),
                                        std::filesystem::path("/")),
           "a '/' root contains every absolute path");
  }

  {
    using microide::util::SameAsNormalizedPath;
    using microide::util::SamePathNormalized;
    const std::vector<std::string> candidates = {
        "/tmp/project/src/main.cpp", "/tmp/project/src/./main.cpp", "/tmp/project/src/../src/main.cpp",
        "/tmp/project/src/other.cpp", "/tmp/project/src", "/tmp/project/srcx/main.cpp", "",
    };
    const std::vector<std::string> references = {
        "/tmp/project/src/main.cpp", "/tmp/project/src", "/tmp", "",
    };
    for (const std::string& reference_text : references) {
      const std::filesystem::path reference(reference_text);
      Expect(!microide::util::PathTextNeedsNormalizing(reference.native()),
             "the test's references must themselves be normalized: '" + reference_text + "'");
      for (const std::string& candidate_text : candidates) {
        const std::filesystem::path candidate(candidate_text);
        Expect(SameAsNormalizedPath(candidate, reference) ==
                   SamePathNormalized(candidate, reference),
               "SameAsNormalizedPath must agree with SamePathNormalized for '" + candidate_text +
                   "' vs '" + reference_text + "'");
      }
    }
  }

  {
    using microide::util::NormalizedParentDirectoryView;
    using microide::util::NormalizedRelativeView;
    const std::vector<std::pair<std::string, std::string>> nested_cases = {
        {"/tmp/project/src/main.cpp", "/tmp/project"},
        {"/tmp/project/src", "/tmp/project"},
        {"/tmp/project/a/b/c/d.txt", "/tmp/project"},
        {"/tmp/project", "/tmp/project"},
        {"a/b/c.cpp", "a/b"},
        {"a/b/c.cpp", "."},
        {"/tmp/x", "/"},
    };
    for (const auto& [candidate_text, root_text] : nested_cases) {
      const std::filesystem::path candidate(candidate_text);
      const std::filesystem::path root_path(root_text);
      const std::string_view view = NormalizedRelativeView(candidate.native(), root_path.native());
      const std::filesystem::path expected =
          candidate == root_path ? std::filesystem::path{} : candidate.lexically_relative(root_path);
      Expect(view == std::string_view(expected.native()),
             "NormalizedRelativeView must agree with lexically_relative for '" + candidate_text +
                 "' under '" + root_text + "': got '" + std::string(view) + "', want '" +
                 expected.string() + "'");
    }

    const std::vector<std::string> parent_shapes = {
        "/tmp/project/src/main.cpp", "/tmp/project", "/tmp", "/x", "a/b/c.cpp", "a/b", "a", "",
    };
    for (const std::string& shape : parent_shapes) {
      const std::filesystem::path path(shape);
      Expect(NormalizedParentDirectoryView(path.native()) ==
                 std::string_view(path.parent_path().native()),
             "NormalizedParentDirectoryView must agree with parent_path for '" + shape +
                 "': got '" + std::string(NormalizedParentDirectoryView(path.native())) +
                 "', want '" + path.parent_path().string() + "'");
    }
    std::string_view walked = "a/b/c/d.txt";
    std::filesystem::path reference("a/b/c/d.txt");
    for (int step = 0; step < 8; ++step) {
      walked = NormalizedParentDirectoryView(walked);
      reference = reference.parent_path();
      Expect(walked == std::string_view(reference.native()),
             "the view-based ancestor walk must track parent_path at every step");
      if (walked.empty()) {
        break;
      }
    }
    Expect(walked.empty(), "the view-based ancestor walk must terminate");
  }

  {
    using microide::util::PathTextNeedsNormalizing;
    const std::vector<std::string> shapes = {
        "",         ".",          "..",         "/",         "a",
        "a/b",      "a/b/c.cpp",  "/a/b/c.cpp", "a/",        "/",
        "./a",      "a/./b",      "a/../b",     "../a",      "a//b",
        "//a",      "a/b//",      "a/b/.",      "a/b/..",    "/../a",
        "a/./",     "./",         "../",        "/.",        "/..",
        "a/b/c/",   "/a",         "a/b/../../c",
    };
    for (const std::string& shape : shapes) {
      const std::filesystem::path path(shape);
      const bool changes = path.lexically_normal().native() != path.native();
      Expect(!changes || PathTextNeedsNormalizing(path.native()),
             "PathTextNeedsNormalizing must not clear a path lexically_normal() rewrites: '" +
                 shape + "' -> '" + path.lexically_normal().string() + "'");
    }
    Expect(!PathTextNeedsNormalizing(std::string_view("/home/user/project/src/main.cpp")),
           "an ordinary absolute path is recognized as already normal (else the scan "
           "saves nothing)");
    Expect(!PathTextNeedsNormalizing(std::string_view("src/main.cpp")),
           "an ordinary relative path is recognized as already normal");
  }

  {
    using microide::util::NormalizedPath;
    using microide::util::NormalizedPathView;
    const std::vector<std::string> shapes = {
        "",        "a",       "a/b/c.cpp", "/a/b/c.cpp", "./a",   "a/./b",
        "a/../b",  "../a",    "a//b",      "a/b/.",      "a/b/..", "/../a",
        "a/b/../../c",
    };
    for (const std::string& shape : shapes) {
      const std::filesystem::path path(shape);
      Expect(NormalizedPath(path).native() == path.lexically_normal().native(),
             "NormalizedPath must answer exactly what lexically_normal() answers: '" + shape + "'");
      std::filesystem::path scratch;
      const std::filesystem::path& viewed = NormalizedPathView(path, scratch);
      Expect(viewed.native() == path.lexically_normal().native(),
             "NormalizedPathView must answer exactly what lexically_normal() answers: '" + shape +
                 "'");
      Expect(microide::util::PathTextNeedsNormalizing(path.native()) == (&viewed != &path),
             "NormalizedPathView must hand back the INPUT exactly when the scan says the path "
             "is already normal: '" + shape + "'");
    }
  }

  {
    using microide::util::PathEqualsOrWithin;
    using microide::util::PathEqualsOrWithinNormalized;
    const std::filesystem::path base("/tmp/project/src");
    const std::vector<std::string> candidates = {
        "/tmp/project/src",        "/tmp/project/src/main.cpp", "/tmp/project/src/./main.cpp",
        "/tmp/project/src/../src/main.cpp", "/tmp/project/other", "/tmp/project/srcx/a.cpp",
        "",
    };
    for (const std::string& text : candidates) {
      const std::filesystem::path candidate(text);
      Expect(PathEqualsOrWithinNormalized(candidate, base) ==
                 PathEqualsOrWithin(candidate.lexically_normal(), base),
             "PathEqualsOrWithinNormalized must match the eager-argument form it replaced: '" +
                 text + "'");
    }
  }

  Expect(ReplacePathPrefix(nested, root / "src", root / "lib") ==
             std::filesystem::path("/tmp/project/lib/main.cpp"),
         "path prefix replacement should preserve the relative suffix");
  Expect(ReplacePathPrefix(root / "docs", root / "docs", root / "manual") ==
             std::filesystem::path("/tmp/project/manual"),
         "path prefix replacement should replace exact-prefix paths");

  Expect(RelativePathWithin(nested, root) == std::optional<std::string>("src/main.cpp"),
         "relative-within should return the forward-slashed nested suffix");
  Expect(RelativePathWithin(root / "src/./main.cpp", root) ==
             std::optional<std::string>("src/main.cpp"),
         "relative-within should normalize `.` segments without I/O");
  Expect(RelativePathWithin(root, root) == std::nullopt,
         "relative-within should reject the root itself (not a nested file)");
  Expect(RelativePathWithin(root / "../sibling/file.cpp", root) == std::nullopt,
         "relative-within should reject a candidate escaping the root via ..");
  Expect(RelativePathWithin(std::filesystem::path{}, root) == std::nullopt,
         "relative-within should reject an empty candidate");
  Expect(RelativePathWithin(nested, std::filesystem::path{}) == std::nullopt,
         "relative-within should reject an empty root");
  Expect(RelativePathWithin(root / "deleted/gone.cpp", root) ==
             std::optional<std::string>("deleted/gone.cpp"),
         "relative-within should label a non-existent path without touching disk");
}

void TestWorkspaceSharedUtf8Editing() {
  std::string text = "a😀b";
  Expect(RemoveLastUtf8Codepoint(&text), "utf8 deletion should succeed for non-empty text");
  Expect(text == "a😀", "utf8 deletion should remove the last full codepoint");
  Expect(RemoveLastUtf8Codepoint(&text), "utf8 deletion should remove a multibyte codepoint");
  Expect(text == "a", "utf8 deletion should preserve earlier codepoints");
  Expect(RemoveLastUtf8Codepoint(&text), "utf8 deletion should remove the last ascii codepoint");
  Expect(text.empty(), "utf8 deletion should empty the string");
  Expect(!RemoveLastUtf8Codepoint(&text), "utf8 deletion should fail for empty strings");
}

void TestWorkspaceSharedUtf8Metrics() {
  const std::string text = "a😀β";
  Expect(Utf8CodepointCount(text) == 3,
         "utf8 codepoint count should treat multibyte sequences as one codepoint");
  Expect(Utf8ByteOffsetForCodepointCount(text, 0) == 0,
         "utf8 byte offset should return zero for zero codepoints");
  Expect(Utf8ByteOffsetForCodepointCount(text, 1) == 1,
         "utf8 byte offset should advance by one for ASCII codepoints");
  Expect(Utf8ByteOffsetForCodepointCount(text, 2) == 5,
         "utf8 byte offset should skip the full emoji sequence");
  Expect(Utf8ByteOffsetForCodepointCount(text, 3) == text.size(),
         "utf8 byte offset should clamp at the end of the string");
}

void TestWorkspaceSharedCollapseWhitespace() {
  Expect(CollapseWhitespace("  alpha\t beta\n\ngamma  ") == "alpha beta gamma",
         "collapse-whitespace should normalize runs of whitespace to single spaces");
  Expect(CollapseWhitespace("single") == "single",
         "collapse-whitespace should preserve strings without whitespace runs");
  Expect(CollapseWhitespace(" \t\r\n ") == "",
         "collapse-whitespace should discard all-whitespace input");
}

void TestWorkspaceSharedChromeTextModel() {
  const std::filesystem::path root = "/tmp/project";
  const auto file_tab = BuildWorkspaceTabTextModel(root, root / "src" / "main.cpp", "fallback");
  Expect(file_tab.display_title == "main.cpp", "a tab title is the file's name, with no unsaved mark");
  Expect(file_tab.tooltip_label == "src/main.cpp",
         "tab text model should shorten tooltips to project-relative paths");

  const auto untitled_tab = BuildWorkspaceTabTextModel(root, {}, "scratch");
  Expect(untitled_tab.display_title == "scratch",
         "tab text model should fall back to the provided title");
  Expect(untitled_tab.tooltip_label == "scratch",
         "tab text model should reuse the fallback title for untitled tooltips");

  Expect(BuildEditorBreadcrumbLabel(root, root / "docs" / "notes.md", false) ==
             "docs/notes.md",
         "editor breadcrumb helper should return the relative editor path");
  const microide::workspace::BreadcrumbText compare_breadcrumb =
      BuildCompareBreadcrumb(root, root / "src" / "compare.txt", "HEAD", "Working tree");
  Expect(compare_breadcrumb.path == "src/compare.txt" && compare_breadcrumb.sides == "HEAD \u2192 Working tree",
         "the compare breadcrumb carries its path and its sides as fields: '" + compare_breadcrumb.path + "', '" +
             compare_breadcrumb.sides + "'");
  Expect(compare_breadcrumb.label == "src \u203a compare.txt \u00b7 HEAD \u2192 Working tree",
         "and shows the path by level, then the sides: '" + compare_breadcrumb.label + "'");
  const microide::workspace::BreadcrumbText merge_breadcrumb =
      BuildMergeBreadcrumb(root, root / "src" / "result.txt", "Incoming", "Current");
  Expect(merge_breadcrumb.path == "src/result.txt" && merge_breadcrumb.sides == "Incoming \u2192 Current" &&
             merge_breadcrumb.label == "src \u203a result.txt \u00b7 Incoming \u2192 Current",
         "the merge breadcrumb is built the same way: '" + merge_breadcrumb.label + "'");
  Expect(BuildCompareBreadcrumb(root, root / "notes.txt", {}, {}).label == "notes.txt" &&
             BuildCompareBreadcrumb(root, {}, "HEAD", "Working tree").label == "HEAD \u2192 Working tree" &&
             BuildCompareBreadcrumb(root, {}, {}, {}).label == "compare",
         "a breadcrumb with no sides, no path or neither shows what it has");
}

void TestWorkspaceReadmeCommandDocsStayInSync() {
  const std::string readme =
      microide::util::NormalizeLineEndings(ReadFile(TestRoot().parent_path() / "README.md"));
  const std::string start_marker = "Current commands:\n";
  const std::string end_marker = "\nMerge example:\n";
  const std::size_t start = readme.find(start_marker);
  const std::size_t end = readme.find(end_marker, start == std::string::npos ? 0 : start);
  Expect(start != std::string::npos && end != std::string::npos && end > start,
         "README should keep a bounded current-commands section");

  std::vector<std::string> documented_commands;
  std::istringstream stream(
      readme.substr(start + start_marker.size(), end - (start + start_marker.size())));
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.starts_with("- `")) {
      continue;
    }
    const std::size_t first_tick = line.find('`');
    const std::size_t last_tick = line.rfind('`');
    if (first_tick == std::string::npos || last_tick == std::string::npos || last_tick <= first_tick) {
      continue;
    }
    documented_commands.push_back(line.substr(first_tick + 1, last_tick - first_tick - 1));
  }

  Expect(documented_commands == WorkspaceShell::DocumentedCommandUsages(),
         "README command docs should stay aligned with the action table");
}

}

void RegisterWorkspaceShellSharedCoreTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceShared/ParseCommandLine", TestWorkspaceSharedParseCommandLine);
  AddTest(tests, "WorkspaceShared/ParseCommandLineIncompleteState",
          TestWorkspaceSharedParseCommandLineIncompleteState);
  AddTest(tests, "WorkspaceShared/QuoteCommandArgRoundTripsRandomArguments",
          TestWorkspaceSharedQuoteCommandArgRoundTripsRandomArguments);
  AddTest(tests, "WorkspaceShellSharedCore/ParseCommandLineBoundsHugeInput",
          TestWorkspaceSharedParseCommandLineBoundsHugeInput);
  AddTest(tests, "WorkspaceShared/UiScaleParsing", TestWorkspaceSharedUiScaleParsing);
  AddTest(tests, "WorkspaceShared/CompletePathIsBounded", TestWorkspaceSharedCompletePathIsBounded);
  AddTest(tests, "WorkspaceShared/CompletePathVanishedDirectoryReturnsEmpty",
          TestWorkspaceSharedCompletePathVanishedDirectoryReturnsEmpty);
  AddTest(tests, "WorkspaceShared/QuoteAndLineEndings", TestWorkspaceSharedQuoteAndLineEndings);
  AddTest(tests, "WorkspaceShared/SplitOnByteKeepsEmptyRecordsAndCarriageReturns", TestWorkspaceSharedSplitSyntaxLines);
  AddTest(tests, "WorkspaceShared/SerializeLines", TestWorkspaceSharedSerializeLines);
  AddTest(tests, "WorkspaceShared/ReadFileText", TestWorkspaceSharedReadFileText);
  AddTest(tests, "WorkspaceShared/AtomicTextWrite", TestWorkspaceSharedAtomicTextWrite);
  AddTest(tests, "WorkspaceShared/OutputChannelsParseAndCacheContextSnippets",
          TestWorkspaceOutputChannelsParseAndCacheContextSnippets);
  AddTest(tests, "WorkspaceShared/OutputChannelsResolvedReferencePathCaches",
          TestWorkspaceOutputChannelsResolvedReferencePathCaches);
  AddTest(tests, "WorkspaceShared/OutputChannelsRemoveChannel",
          TestWorkspaceOutputChannelsRemoveChannel);
  AddTest(tests, "WorkspaceShared/OutputChannelsOpenTailStaysWithinTheLineCap",
          TestWorkspaceOutputChannelsOpenTailStaysWithinTheLineCap);
  AddTest(tests, "WorkspaceShared/DebugConsoleJoinsOutputThatArrivesInPieces",
          TestDebugConsoleJoinsOutputThatArrivesInPieces);
  AddTest(tests, "WorkspaceShared/OutputChannelsAppendKeepsMetadataCacheStable",
          TestWorkspaceOutputChannelsAppendKeepsMetadataCacheStable);
  AddTest(tests, "WorkspaceShared/OutputChannelsCapsEntries",
          TestWorkspaceOutputChannelsCapsEntries);
  AddTest(tests, "WorkspaceShared/OutputChannelsCapLargeLineBytes",
          TestWorkspaceOutputChannelsCapLargeLineBytes);
  AddTest(tests, "WorkspaceShared/OutputChannelsCapRetainedBytes",
          TestWorkspaceOutputChannelsCapRetainedBytes);
  AddTest(tests, "WorkspaceShared/OutputReferenceRejectsZeroLineOrColumn",
          TestWorkspaceOutputReferenceRejectsZeroLineOrColumn);
  AddTest(tests, "WorkspaceShared/CommandCompletionHelpers",
          TestWorkspaceSharedCommandCompletionHelpers);
  AddTest(tests, "WorkspaceShared/CommandLineCompletionIncludesPluginCommandsByReference",
          TestCommandLineCompletionIncludesPluginCommandsByReference);
  AddTest(tests, "Workspace/CommandRegistry", TestWorkspaceCommandRegistry);
  AddTest(tests, "Workspace/MenuRegistry", TestWorkspaceMenuRegistry);
  AddTest(tests, "Workspace/MenuRegistryLspAvailabilityLabels",
          TestWorkspaceMenuRegistryLspAvailabilityLabels);
  AddTest(tests, "Workspace/SidebarRegistry", TestWorkspaceSidebarRegistry);
  AddTest(tests, "WorkspaceShared/PathAndCaseHelpers", TestWorkspaceSharedPathAndCaseHelpers);
  AddTest(tests, "WorkspaceShared/PathMutationHelpers", TestWorkspaceSharedPathMutationHelpers);
  AddTest(tests, "WorkspaceShared/Utf8Editing", TestWorkspaceSharedUtf8Editing);
  AddTest(tests, "WorkspaceShared/Utf8Metrics", TestWorkspaceSharedUtf8Metrics);
  AddTest(tests, "WorkspaceShared/CollapseWhitespace", TestWorkspaceSharedCollapseWhitespace);
  AddTest(tests, "WorkspaceShared/ChromeTextModel", TestWorkspaceSharedChromeTextModel);
  AddTest(tests, "Workspace/ReadmeCommandDocsStayInSync",
          TestWorkspaceReadmeCommandDocsStayInSync);
}

}
