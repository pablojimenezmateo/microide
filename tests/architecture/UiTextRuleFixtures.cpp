#include "architecture/ArchitectureRuleFixtures.h"

#include "TestSupport.h"
#include "architecture/WorkspaceViewModelArchitectureRules.h"

#include <filesystem>
#include <string>

namespace microide::tests::architecture {

void RunSideNameRuleFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  std::filesystem::create_directories(root / "src/workspace/services");
  WriteFile(root / "src/workspace/services/RemoteHostService.cpp",
            "const char* a = \"Keep Local\"; const char* b = \"Take Remote\";\n");
  const std::filesystem::path probe = root / "src/workspace/Probe.cpp";
  const auto flags = [&](const std::string& source) {
    WriteFile(probe, source);
    return !CheckSideNamesAreLocalAndRemote(root).violations.empty();
  };

  Expect(flags("const char* k = \"Keep Mine\";\n"), "the side rule must flag Keep Mine");
  Expect(flags("const char* k = \"Take All Host's\";\n"), "the side rule must flag Take All Host's");
  Expect(flags("const char* k = \"Accept Theirs\";\n"), "the side rule must flag Accept Theirs");
  Expect(flags("const char* k = \"Git: Accept Current (Keep Ours)\";\n"),
         "the side rule must flag a palette title naming Current / Ours");
  Expect(flags("std::string t = name + \" (yours)\";\n"), "the side rule must flag a (yours) suffix");
  Expect(flags("draw(r, \"Theirs\");\n"), "the side rule must flag a bare Theirs caption");

  WriteFile(probe,
            "const char* a = \"Accept Remote\"; const char* b = \"main.c (local)\";\n"
            "const char* c = \"Your ~/.ssh/config applies.\";\n"
            "const char* d = \"please commit your changes or stash them\";\n"
            "const char* e = \"Incoming Calls\";\n"
            "// was \"Keep Mine\" until 2026-10-29\n");
  {
    const RuleResult clean = CheckSideNamesAreLocalAndRemote(root);
    Expect(clean.violations.empty() && clean.missing_targets.empty(),
           "the side rule must pass Local/Remote labels, prose and comments");
  }

  WriteFile(root / "src/workspace/services/RemoteHostService.cpp", "int x = 0;\n");
  WriteFile(probe, "int y = 0;\n");
  Expect(!CheckSideNamesAreLocalAndRemote(root).violations.empty(),
         "the side rule must report its anchor moved");
}

void RunDerivedSurfacePaintRuleFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  const std::filesystem::path file = root / "src/workspace/render/WorkspaceShellRenderChrome.cpp";
  std::filesystem::create_directories(file.parent_path());
  const auto flags = [&](const std::string& body) {
    WriteFile(file, "void WorkspaceShell::RenderWindowChrome(SDL_Renderer* r, const WorkspaceLayout& l) const {\n" +
                        body + "\n}\nvoid Other() { context_.x(); }\n");
    return !CheckDerivedSurfacePaintReadsOnlyItsSnapshot(root).violations.empty();
  };
  Expect(flags("  auto vm = RenderViewModelBuilder(context_).BuildStatusBar(l, status_bar_service_);"),
         "the derived-paint rule must flag a view model built in paint");
  Expect(flags("  if (PointerOver(rect)) {}"), "the derived-paint rule must flag the live pointer");
  Expect(flags("  const auto t = SDL_GetTicks();"), "the derived-paint rule must flag the clock");
  Expect(flags("  MakeEditorTabService().Active();"), "the derived-paint rule must flag a service");
  Expect(!flags("  const PreparedFrameState& frame = frame_state_;  // not context_ here\n"
                "  DrawFilledRect(r, frame.status_bar.rect, theme_.chrome_background);"),
         "the derived-paint rule must pass a paint that reads only the prepared frame");
  const std::filesystem::path helpers = root / "src/workspace/render/ProbeHelpers.cpp";
  const auto calls = [&](const std::string& helper_text) {
    WriteFile(helpers, helper_text);
    WriteFile(file, "void WorkspaceShell::RenderWindowChrome(SDL_Renderer* r, const WorkspaceLayout& l) const {\n"
                    "  DrawProbe(r);\n}\n");
    const bool flagged = !CheckDerivedSurfacePaintReadsOnlyItsSnapshot(root).violations.empty();
    std::filesystem::remove(helpers);
    return flagged;
  };
  Expect(calls("void WorkspaceShell::DrawProbe(SDL_Renderer* r) const {\n  if (context_.prompts.dirty_visible) {}\n}\n"),
         "the derived-paint rule must flag a member the paint calls that reads live state");
  Expect(calls("void WorkspaceShell::DrawProbe(SDL_Renderer* r) const {\n  LabelOf(r);\n}\n"
               "std::string_view WorkspaceShell::LabelOf(SDL_Renderer*) const {\n"
               "  return editor_blame_overlay_service_.Label();\n}\n"),
         "the derived-paint rule must flag a live read two calls down");
  Expect(!calls("void WorkspaceShell::DrawProbe(SDL_Renderer* r) const {\n"
                "  DrawFilledRect(r, frame_state_.status_bar.rect, theme_.border);  // not context_\n}\n"
                "void Unrelated() { context_.x(); }\n"),
         "the derived-paint rule must pass a member the paint calls that reads only the prepared frame");
  const std::filesystem::path header = root / "src/workspace/render/ProbeInputs.h";
  const auto handed = [&](const std::string& parameters, const std::string& header_text) {
    WriteFile(header, header_text);
    WriteFile(file, "void WorkspaceShell::RenderWindowChrome(" + parameters + ") const {\n  Draw(r);\n}\n");
    return !CheckDerivedSurfacePaintReadsOnlyItsSnapshot(root).violations.empty();
  };
  Expect(handed("SDL_Renderer* r, const editor::DiagnosticsStore& diagnostics", ""),
         "the derived-paint rule must flag a store passed as a parameter");
  Expect(handed("SDL_Renderer* r, EditorTabService* tabs", ""),
         "the derived-paint rule must flag a service passed as a parameter");
  Expect(handed("SDL_Renderer* r, const ProbeInputs& inputs",
                "struct ProbeInputs {\n  const editor::DiagnosticsStore* diagnostics_store = nullptr;\n};\n"),
         "the derived-paint rule must flag a store reached through an inputs struct");
  Expect(handed("SDL_Renderer* r, const ProbeInputs& inputs",
                "struct ProbeInputs {\n  const ProbePaint* paint = nullptr;\n};\n"
                "struct ProbePaint {\n  bool focused = false;\n  GitBlameService* blame = nullptr;\n};\n"),
         "the derived-paint rule must flag a service two structs down");
  Expect(handed("SDL_Renderer* r, const GhostInputs& inputs", "struct ProbeInputs {};\n"),
         "the derived-paint rule must report an inputs struct it cannot find");
  Expect(!handed("SDL_Renderer* r, const ProbeInputs& inputs, const render::Theme& theme, std::size_t pane",
                 "struct ProbeInputs {\n  // no DiagnosticsStore here: prep resolved the file's\n"
                 "  const ProbePaint* paint = nullptr;\n};\n"
                 "struct ProbePaint {\n  std::span<const editor::PublishedDiagnostic> diagnostics;\n"
                 "  const editor::FileDecorations* decorations = nullptr;\n"
                 "  std::string_view note = \"not a WorkspaceContext\";\n};\n"),
         "the derived-paint rule must pass prepared inputs that hold resolved data only");
  std::filesystem::remove(header);
  WriteFile(file, "void WorkspaceShell::RenderSomethingElse() {}\n");
  Expect(!CheckDerivedSurfacePaintReadsOnlyItsSnapshot(root).violations.empty(),
         "the derived-paint rule must report a migrated function it cannot find");
  std::filesystem::remove(file);
  const RuleResult gone = CheckDerivedSurfacePaintReadsOnlyItsSnapshot(root);
  Expect(!gone.missing_targets.empty(), "the derived-paint rule must report a missing file");
}

void RunEditorRowDrawRuleFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  const std::filesystem::path header = root / "src/editor/EditorRowRecord.h";
  const std::filesystem::path source = root / "src/editor/EditorRowRecord.cpp";
  std::filesystem::create_directories(header.parent_path());
  const std::string clean_header =
      "#include \"editor/DiagnosticsStore.h\"\nstruct EditorRowRecord {\n  float y = 0.0f;\n};\n";
  const auto flags = [&](const std::string& header_text, const std::string& body) {
    WriteFile(header, header_text);
    WriteFile(source, "#include \"editor/EditorRowRecord.h\"\n"
                      "void DrawEditorRowRecord(SDL_Renderer* renderer, const EditorRowRecord& record) {\n" +
                          body + "\n}\n");
    return !CheckEditorRowDrawReadsOnlyItsRecord(root).violations.empty();
  };
  Expect(!flags(clean_header, "  DrawFilledRect(renderer, record.y);  // never a TextViewport\n"
                              "  Log(\"no DiagnosticsStore here\");"),
         "the row-draw rule must pass a draw that reads only its record");
  Expect(flags(clean_header, "  const TextViewport& viewport = Live();"),
         "the row-draw rule must flag the live viewport");
  Expect(flags(clean_header, "  if (const DiagnosticsStore* store = Diagnostics()) {}"),
         "the row-draw rule must flag a store");
  Expect(flags(clean_header, "  const auto now = SDL_GetTicksNS();"), "the row-draw rule must flag the clock");
  Expect(flags(clean_header + "struct RowExtras {\n  const EditorTabService* tabs = nullptr;\n};\n", "  Draw();"),
         "the row-draw rule must flag a service the record's header reaches");
  Expect(flags("#include \"editor/TextViewport.h\"\n" + clean_header, "  Draw();"),
         "the row-draw rule must flag a live include");
  WriteFile(header, clean_header);
  WriteFile(source, "void DrawSomethingElse() {}\n");
  Expect(!CheckEditorRowDrawReadsOnlyItsRecord(root).violations.empty(),
         "the row-draw rule must report a draw it cannot find");
  std::filesystem::remove(source);
  Expect(!CheckEditorRowDrawReadsOnlyItsRecord(root).missing_targets.empty(),
         "the row-draw rule must report a missing file");
}

void RunDrawRecorderRuleFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  const std::filesystem::path primitives = root / "src/render/SurfacePrimitives.h";
  const std::filesystem::path line = root / "src/render/ClipStableLine.h";
  const std::filesystem::path text = root / "src/render/TextRenderer.cpp";
  std::filesystem::create_directories(primitives.parent_path());
  const std::string recorded =
      "  if (DrawRecorder* recorder = ActiveDrawRecorder()) {\n    recorder->Keep();\n    return;\n  }\n";
  const std::string clean_line = "inline void RenderClipStableLine(SDL_Renderer* r) {\n" + recorded +
                                 "  SDL_RenderLine(r, 0, 0, 1, 1);\n}\n";
  const std::string clean_text = "void TextRenderer::DrawString(SDL_Renderer* r) const {\n" + recorded +
                                 "  backend_->DrawString(r);\n}\n";
  const auto flags = [&](const std::string& primitive_text, const std::string& text_source) {
    WriteFile(primitives, primitive_text);
    WriteFile(line, clean_line);
    WriteFile(text, text_source);
    return !CheckDrawPrimitivesConsultTheDrawRecorder(root).violations.empty();
  };
  const std::string clean_fill = "inline void FillRect(SDL_Renderer* r, const SDL_FRect& rect) {\n" + recorded +
                                 "  SDL_RenderFillRect(r, &rect);\n}\n";
  Expect(!flags("inline void SetDrawColor(SDL_Renderer* r) {\n  SDL_SetRenderDrawColor(r, 0, 0, 0, 0);\n}\n\n" +
                    clean_fill + "\ninline int Helper() {\n  return 1;  // SDL_RenderFillRect(r, nullptr);\n}\n",
                clean_text),
         "the draw-recorder rule must pass primitives that record, and helpers that draw nothing");
  Expect(flags(clean_fill + "\ninline void Outline(SDL_Renderer* r, const SDL_FRect& rect) {\n"
                            "  SDL_RenderRect(r, &rect);\n}\n",
               clean_text),
         "the draw-recorder rule must flag a primitive that draws without recording");
  Expect(flags(clean_fill, clean_text + "\nvoid TextRenderer::DrawRuns(SDL_Renderer* r) const {\n"
                                        "  backend_->DrawRuns(r);\n}\n"),
         "the draw-recorder rule must flag a text draw that does not record");
  Expect(flags("inline int Helper() {\n  return 1;\n}\n", clean_text),
         "the draw-recorder rule must report a primitives file with no draw in it");
  std::filesystem::remove(line);
  Expect(!CheckDrawPrimitivesConsultTheDrawRecorder(root).missing_targets.empty(),
         "the draw-recorder rule must report a missing file");
}

void RunHintSeparatorRuleFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path();
  std::filesystem::create_directories(root / "src/workspace/git");
  std::filesystem::create_directories(root / "src/workspace/control");
  std::filesystem::create_directories(root / "src/compare");
  std::filesystem::create_directories(root / "src/editor");

  WriteFile(root / "src/workspace/WorkspaceUiText.h",
            "inline constexpr std::string_view kFactSeparator = \" \\u00b7 \";\n"
            "void AppendHintSegment(std::string& line, std::string_view s);\n");

  const std::filesystem::path probe = root / "src/workspace/git/GitSidebarCommandCenter.cpp";
  const auto flags = [&](const std::filesystem::path& path, const std::string& source) {
    WriteFile(path, source);
    const RuleResult result = CheckHintSegmentsUseTheSharedSeparator(root);
    std::filesystem::remove(path);
    return !result.violations.empty();
  };
  const auto passes = [&](const std::filesystem::path& path, const std::string& source) {
    WriteFile(path, source);
    const RuleResult result = CheckHintSegmentsUseTheSharedSeparator(root);
    std::filesystem::remove(path);
    return result.violations.empty() && result.missing_targets.empty();
  };

  Expect(flags(probe, "void AppendHintSegment(std::string& l, std::string_view s) {}\n"),
         "the hint rule must still flag a redefined AppendHintSegment");
  Expect(flags(probe, "const char* k = \"Enter default  |  r refresh\";\n"),
         "the hint rule must flag a key-hint separator typed inline into a literal");
  Expect(passes(probe, "const char* k = \"Enter default \\u00b7 r refresh\";\n"),
         "the hint rule must pass a composed line that uses the shared separator");
  Expect(passes(probe, "// was \"Enter default  |  r refresh\" until 2026-09-19\nint k = 0;\n"),
         "the hint rule must not flag a comment that quotes the old separator");

  Expect(flags(probe, "void F(std::string& label) { label += \" | \"; }\n"),
         "the separator rule must flag a pipe joiner in workspace text");
  Expect(flags(probe, "std::string F(std::string a, std::string b){ return a + \"  |  \" + b; }\n"),
         "the separator rule must flag a double-spaced pipe joiner in workspace text");
  Expect(flags(probe, "void F(std::string& label) { label += \" -> \"; }\n"),
         "the separator rule must flag an ASCII arrow joiner in workspace text");
  Expect(flags(probe, "void F(std::string& label) { label += \" | remaining \"; }\n") &&
             flags(probe, "void F(std::string& label) { label += \"files -> \"; }\n"),
         "the separator rule must flag a literal that opens or closes with a retired joiner");
  Expect(passes(probe, "void F(std::string& label) { label += kFactSeparator; label += kDirectionArrow; }\n"),
         "the separator rule must pass text joined with the shared constants");
  Expect(passes(probe, "const char* k = \"usage: tool (a | b) [--x]\";\nconst char* m = \"cache-hit -> popup\";\n"
                       "const char* d = \"| \";\nbool F(int a, int b) { return a | b; }\n"),
         "the separator rule must pass a pipe or an arrow that is not a joiner");
  Expect(passes(root / "src/workspace/control/ControlProtocol.cpp",
                "void F(std::string& text) { text += \" | \"; text += \" -> \"; }\n"),
         "the separator rule must exempt protocol text under control/");
  Expect(passes(root / "src/editor/Probe.cpp", "std::string F(std::string a){ return a + \" | \" + a + \"  |  \"; }\n"),
         "the separator rule's joiner half must stay inside src/workspace and src/compare");
  Expect(flags(root / "src/compare/Probe.cpp", "void F(std::string& text) { text += \" -> \"; }\n"),
         "the separator rule must flag an ASCII arrow joiner in compare text");
  Expect(passes(root / "src/compare/Probe.cpp", "void F(std::string& text) { text += util::kDirectionArrow; }\n"),
         "the separator rule must pass compare text joined with the shared constant");

  std::filesystem::remove_all(root / "src/compare");
  {
    const RuleResult moved = CheckHintSegmentsUseTheSharedSeparator(root);
    Expect(!moved.missing_targets.empty(), "the separator rule must report a missing compare/ directory");
  }
  std::filesystem::create_directories(root / "src/compare");
  std::filesystem::remove_all(root / "src/workspace/control");
  {
    const RuleResult moved = CheckHintSegmentsUseTheSharedSeparator(root);
    Expect(!moved.missing_targets.empty(), "the separator rule must report a missing control/ directory");
  }
  std::filesystem::remove(root / "src/workspace/WorkspaceUiText.h");
  {
    const RuleResult moved = CheckHintSegmentsUseTheSharedSeparator(root);
    Expect(!moved.missing_targets.empty(), "the separator rule must report a missing WorkspaceUiText.h");
  }
}

}
