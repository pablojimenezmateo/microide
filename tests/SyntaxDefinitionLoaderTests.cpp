#include "TestSupport.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#if MICROIDE_PERF_HARNESS_BUILD
#include "perf/AllocationCounter.h"
#endif

#include "editor/HighlightPrefetchService.h"
#include "editor/RuntimeSyntaxRegistry.h"
#include "editor/SyntaxDefinitionLoader.h"
#include "editor/TextViewport.h"
#include "util/PerformanceCounters.h"

namespace microide::tests {
namespace {

namespace runtime_syntax = microide::editor::runtime_syntax;

void TestDiscoverDedupesDirectoryContributedTwice() {
  TemporaryDirectory dir;
  WriteFile(dir.path() / "a.lua", "return {}");
  WriteFile(dir.path() / "b.lua", "return {} -- second");

  runtime_syntax::SyntaxSourceFingerprint single;
  runtime_syntax::SyntaxSourceFingerprint doubled;
  const std::uint64_t once = single.Compute({dir.path()});
  const std::uint64_t twice = doubled.Compute({dir.path(), dir.path()});
  Expect(once == twice,
         "duplicate syntax directory must produce an identical fingerprint (files deduped)");
}

void TestFingerprintTracksContentChanges() {
  TemporaryDirectory dir;
  const std::filesystem::path file = dir.path() / "grammar.lua";
  WriteFile(file, "return {}");

  runtime_syntax::SyntaxSourceFingerprint fingerprint;
  const std::uint64_t before = fingerprint.Compute({dir.path()});

  const std::uint64_t unchanged = fingerprint.Compute({dir.path()});
  Expect(before == unchanged, "unchanged sources must yield an identical fingerprint");

  WriteFile(file, "return {} -- edited body, deliberately longer than before");
  const std::uint64_t after = fingerprint.Compute({dir.path()});
#if MICROIDE_HAS_LUA_PLUGINS
  Expect(before != after, "a content edit must change the fingerprint");
#else
  Expect(after == 0, "fingerprint is 0 when Lua plugins are disabled");
#endif
}

void TestCompileAndPrewarmDefinitionAreSafe() {
  runtime_syntax::CompileDefinition(0);
  runtime_syntax::CompileDefinition(9'999'999);

  runtime_syntax::EnsureInitialized();
  const std::vector<std::string> lines = {"#include <cstdio>", "int main() { return 0; }"};
  const std::uint32_t definition_id =
      runtime_syntax::DetectState(std::filesystem::path("prewarm.cpp"), lines).definition_id;
  runtime_syntax::CompileDefinition(definition_id);
  runtime_syntax::CompileDefinition(definition_id);

  editor::HighlightPrefetchService service;
  service.PrewarmDefinition(definition_id);
  service.PrewarmDefinition(0);
  service.Shutdown();
  Expect(true, "CompileDefinition/PrewarmDefinition complete without crashing");
}

void TestHighlightPrefetchServiceDestructorDrainsWithoutShutdown() {
  runtime_syntax::EnsureInitialized();
  const std::vector<std::string> lines = {"int main() { return 0; }"};
  const std::uint32_t definition_id =
      runtime_syntax::DetectState(std::filesystem::path("dtor.cpp"), lines).definition_id;
  {
    editor::HighlightPrefetchService service;
    service.PrewarmDefinition(definition_id);
  }
  Expect(true, "destroying the service with queued work must not crash or leak the worker");
}

void TestADeepJumpPrefetchesItsWindowAgainOnceTheCheckpointsArrive() {
  editor::TextViewport viewport;
  std::string content;
  for (int i = 0; i < 4096; ++i) {
    content += "int value = 42;\n";
  }
  viewport.LoadContent(content, "/tmp/prefetch-after-checkpoints.cpp");
  (void)viewport.HighlightedLineTokens(0);
  constexpr std::size_t kTop = 3900;
  constexpr std::size_t kCount = 120;
  editor::HighlightPrefetchService service;
  const auto wants_the_window = [&] {
    return viewport.HasHighlightPrefetchGap(kTop, kCount) &&
           service.Admit(editor::HighlightPrefetchService::WindowOf(viewport, kTop, kCount));
  };

  Expect(wants_the_window(), "fixture: the jump asks for its window");
  const editor::HighlightPrefetchRequest guessed = viewport.BuildHighlightPrefetchRequest(kTop, kCount);
  Expect(!guessed.start_state_exact, "fixture: so far from a checkpoint the start state is a guess");
  int checkpoint_batches = 0;
  while (const auto backfill = viewport.TakeHighlightCheckpointBackfillRequest()) {
    viewport.InstallHighlightCheckpoints(editor::ComputeHighlightCheckpoints(*backfill));
    (void)viewport.BuildHighlightPrefetchRequest(kTop, 1);
    Expect(++checkpoint_batches < 1000, "fixture: the backfill ends");
  }
  viewport.InstallPrefetchedHighlights(editor::ComputeHighlightPrefetch(guessed));
  Expect(viewport.HasHighlightPrefetchGap(kTop, kCount),
         "fixture: the guessed result is dropped, the checkpoints made it stale");

  if (wants_the_window()) {
    viewport.InstallPrefetchedHighlights(
        editor::ComputeHighlightPrefetch(viewport.BuildHighlightPrefetchRequest(kTop, kCount)));
  }
  const std::uint64_t before = util::ReadPerformanceCounter(util::PerfCounterId::EditorHighlightCacheForcedMisses);
  for (std::size_t line = kTop; line < kTop + kCount; ++line) {
    (void)viewport.HighlightedLineTokens(line);
  }
  const std::uint64_t at_paint =
      util::ReadPerformanceCounter(util::PerfCounterId::EditorHighlightCacheForcedMisses) - before;
  Expect(at_paint == 0, "the window is asked for again once its dropped result left it empty; rows left to "
                        "highlight at paint: " + std::to_string(at_paint) + " of " + std::to_string(kCount));
}

void TestARuleThatListsItselfIsRefused() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory dir;
  WriteFile(dir.path() / "a.lua", R"lua(
local comment = { group = "comment", start = "/%*", ["end"] = "%*/" }
comment.rules = { comment }
return { filetype = "nested", files = { "%.nested$" }, rules = { comment } }
)lua");
  WriteFile(dir.path() / "b.lua", R"lua(
return { filetype = "plain", files = { "%.plain$" }, rules = { { group = "comment", pattern = "#.*" } } }
)lua");
  std::vector<std::string> errors;
  const auto definitions = runtime_syntax::LoadDefinitionsFromDirectories({dir.path()}, &errors);
  Expect(errors.size() == 1 && errors.front().find("nested too deeply") != std::string::npos,
         "the file whose rule lists itself is reported: " +
             (errors.empty() ? std::string("no error") : errors.front()));
  Expect(definitions.size() == 1 && definitions.front().filetype == "plain", "and the other file still loads");
}

constexpr char kPrecompiledLua54Definition[] =
    "\x1B\x4C\x75\x61\x54\x00\x19\x93\x0D\x0A\x1A\x0A\x04\x08\x08\x78\x56\x00\x00\x00\x00\x00\x00\x00"
    "\x00\x00\x00\x00\x28\x77\x40\x01\x80\x80\x80\x00\x01\x03\x93\x51\x00\x00\x00\x13\x00\x03\x00\x52"
    "\x00\x00\x00\x12\x80\x00\x01\x93\x00\x00\x01\x52\x00\x00\x00\x03\x81\x01\x00\xCE\x00\x01\x00\x12"
    "\x00\x02\x01\x93\x00\x00\x01\x52\x00\x00\x00\x13\x01\x02\x00\x52\x00\x00\x00\x12\x81\x05\x06\x12"
    "\x81\x07\x08\xCE\x00\x01\x00\x12\x00\x04\x01\x46\x00\x02\x01\x46\x00\x01\x01\x89\x04\x89\x66\x69"
    "\x6C\x65\x74\x79\x70\x65\x04\x89\x63\x6F\x6D\x70\x69\x6C\x65\x64\x04\x86\x66\x69\x6C\x65\x73\x04"
    "\x82\x78\x04\x86\x72\x75\x6C\x65\x73\x04\x86\x67\x72\x6F\x75\x70\x04\x88\x63\x6F\x6D\x6D\x65\x6E"
    "\x74\x04\x88\x70\x61\x74\x74\x65\x72\x6E\x04\x82\x23\x81\x01\x00\x00\x80\x80\x80\x80\x80";

void TestAPrecompiledDefinitionIsRefused() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory dir;
  WriteFile(dir.path() / "compiled.lua",
            std::string(kPrecompiledLua54Definition, sizeof(kPrecompiledLua54Definition) - 1));
  std::vector<std::string> errors;
  const auto definitions = runtime_syntax::LoadDefinitionsFromDirectories({dir.path()}, &errors);
  Expect(definitions.empty(), "bytecode is not verified by Lua, so a definition file is source text only; loaded " +
                                  std::to_string(definitions.size()));
  Expect(errors.size() == 1 && errors.front().find("compiled.lua") != std::string::npos,
         "and the file is reported: " + (errors.empty() ? std::string("no error") : errors.front()));
}

void TestRulesNestAsDeepAsTheLimit() {
#if !MICROIDE_HAS_LUA_PLUGINS
  return;
#endif
  TemporaryDirectory dir;
  WriteFile(dir.path() / "deep.lua", R"lua(
local rule = { group = "comment", pattern = "x" }
for _ = 1, 31 do
  rule = { group = "comment", start = "a", ["end"] = "b", rules = { rule } }
end
return { filetype = "deep", files = { "%.deep$" }, rules = { rule } }
)lua");
  std::vector<std::string> errors;
  const auto definitions = runtime_syntax::LoadDefinitionsFromDirectories({dir.path()}, &errors);
  Expect(errors.empty() && definitions.size() == 1,
         "rules nested 32 deep load: " + (errors.empty() ? std::string("no error") : errors.front()));
  std::size_t depth = 0;
  for (const auto* rules = &definitions.front().rules; !rules->empty(); rules = &rules->front().children) {
    ++depth;
  }
  Expect(depth == 32, "with every level kept: " + std::to_string(depth));
}

void TestDetectStateBoundsHeadCopyOnANewlineFreeBuffer() {
  runtime_syntax::EnsureInitialized();
  const std::vector<std::string> huge_single_line = {
      std::string(8u * 1024u * 1024u, 'x')};

  const std::uint32_t expected =
      runtime_syntax::DetectState(std::filesystem::path("short.cpp"),
                                  std::vector<std::string>{"int main() { return 0; }"})
          .definition_id;
  const std::uint32_t huge =
      runtime_syntax::DetectState(std::filesystem::path("minified.cpp"), huge_single_line)
          .definition_id;
  Expect(huge == expected,
         "a newline-free buffer must still resolve the same definition as a short one");

#if MICROIDE_PERF_HARNESS_BUILD
  (void)runtime_syntax::DetectState(std::filesystem::path("minified.cpp"), huge_single_line);
  const auto before = microide::tests::perf::Allocations::Snapshot();
  (void)runtime_syntax::DetectState(std::filesystem::path("minified.cpp"), huge_single_line);
  const auto delta = microide::tests::perf::Allocations::DeltaSince(before);
  Expect(delta.bytes_allocated < 256 * 1024,
         "detecting a filetype on an 8 MB single-line buffer must not copy the buffer");
#endif
}

}

void RegisterSyntaxDefinitionLoaderTests(std::vector<TestCase>& tests) {
  AddTest(tests, "SyntaxDefinitionLoader/DiscoverDedupesDirectoryContributedTwice",
          TestDiscoverDedupesDirectoryContributedTwice);
  AddTest(tests, "SyntaxDefinitionLoader/FingerprintTracksContentChanges",
          TestFingerprintTracksContentChanges);
  AddTest(tests, "SyntaxDefinitionLoader/CompileAndPrewarmDefinitionAreSafe",
          TestCompileAndPrewarmDefinitionAreSafe);
  AddTest(tests, "HighlightPrefetch/ADeepJumpPrefetchesItsWindowAgainOnceTheCheckpointsArrive",
          TestADeepJumpPrefetchesItsWindowAgainOnceTheCheckpointsArrive);
  AddTest(tests, "SyntaxDefinitionLoader/ARuleThatListsItselfIsRefused", TestARuleThatListsItselfIsRefused);
  AddTest(tests, "SyntaxDefinitionLoader/RulesNestAsDeepAsTheLimit", TestRulesNestAsDeepAsTheLimit);
  AddTest(tests, "SyntaxDefinitionLoader/APrecompiledDefinitionIsRefused", TestAPrecompiledDefinitionIsRefused);
  AddTest(tests, "SyntaxDefinitionLoader/DetectStateBoundsHeadCopyOnANewlineFreeBuffer",
          TestDetectStateBoundsHeadCopyOnANewlineFreeBuffer);
  AddTest(tests, "SyntaxDefinitionLoader/HighlightPrefetchServiceDestructorDrainsWithoutShutdown",
          TestHighlightPrefetchServiceDestructorDrainsWithoutShutdown);
}

}
