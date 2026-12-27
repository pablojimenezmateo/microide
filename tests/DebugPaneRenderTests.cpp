#include "TestSupport.h"

#include "support/RetainedRedraw.h"
#include "support/SoftwareCanvas.h"
#include "WorkspaceShellEventHelpers.h"

#include "render/PaintElement.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/render/DebugPaneHeaderPaint.h"
#include "workspace/render/WorkspaceShellRenderPrimitives.h"

#include "workspace/debug/DapProtocol.h"
#include "workspace/debug/DebugPaneRegistry.h"
#include "workspace/debug/DebugPaneSections.h"
#include "workspace/debug/DebugVariablesModel.h"
#include "workspace/debug/DebugViewModel.h"
#include "workspace/UiMetrics.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

#include <SDL3/SDL.h>

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::DebugPaneMode;
using microide::workspace::DebugStackFrameView;
using microide::workspace::WorkspaceShell;
using WorkspaceShellTestAccess = microide::workspace::WorkspaceShell::TestAccess;
namespace dap = microide::workspace::dap_protocol;

constexpr int kWindowWidth = 1280;
constexpr int kWindowHeight = 800;

std::filesystem::path MakeProject(const std::filesystem::path& root) {
  std::filesystem::create_directories(root);
  const std::filesystem::path source = root / "main.cpp";
  std::string text;
  for (int i = 0; i < 200; ++i) {
    text += "int line_" + std::to_string(i) + " = " + std::to_string(i) + ";\n";
  }
  WriteFile(source, text);
  return source;
}

void OpenDebugShell(WorkspaceShell& shell, const std::filesystem::path& root,
                    const std::filesystem::path& source) {
  WorkspaceShellTestAccess::SetProjectRoot(shell, root);
  WorkspaceShellTestAccess::SetWindowSize(shell, kWindowWidth, kWindowHeight);
  WorkspaceShellTestAccess::OpenSingleEditorTab(shell, source);
  Expect(WorkspaceShellTestAccess::SetSettingValueTransient(shell, "debug.enabled", "true"),
         "the debug pane only builds a view model when debug.enabled is on");
  WorkspaceShellTestAccess::SetDebugPaneVisible(shell, true);
}

void SeedCallStack(WorkspaceShell& shell, const std::filesystem::path& source,
                   std::size_t frame_count) {
  auto& execution = WorkspaceShellTestAccess::DebugExecution(shell);
  execution.stopped = true;
  execution.thread_id = 1;
  execution.stop_reason = "breakpoint";
  execution.frames.clear();
  for (std::size_t i = 0; i < frame_count; ++i) {
    DebugStackFrameView frame;
    frame.id = static_cast<int>(i) + 1;
    frame.SetSource(source.string());
    frame.line = i;
    frame.display_primary = "frame_function_with_a_long_name_" + std::to_string(i);
    frame.display_secondary =
        source.string() + ":" + std::to_string(i + 1) + " (a very long trailing detail)";
    execution.frames.push_back(std::move(frame));
  }
  execution.focused_frame_index = 0;
  execution.threads = {{1, "Thread 1: main"}, {2, "Thread 2: worker"}};
  execution.focused_thread_id = 1;
  execution.sessions = {{1, "launch (paused)", false}, {2, "server", true}};
  execution.focused_session_id = 1;
}

void SeedVariables(WorkspaceShell& shell, int child_count) {
  auto& variables = WorkspaceShellTestAccess::DebugVariables(shell);
  variables.BeginFrame(1);
  std::vector<dap::DapScope> scopes;
  dap::DapScope locals;
  locals.name = "Locals";
  locals.variables_reference = 1000;
  scopes.push_back(locals);
  dap::DapScope registers;
  registers.name = "Registers";
  registers.variables_reference = 2000;
  scopes.push_back(registers);
  variables.ApplyScopes(scopes);

  std::vector<dap::DapVariable> children;
  for (int i = 0; i < child_count; ++i) {
    dap::DapVariable variable;
    variable.name = "local_" + std::to_string(i);
    variable.value = "0x" + std::to_string(i * 1234) + " <a long enough value to be clipped>";
    variable.type = "int";
    variable.variables_reference = (i % 3 == 0) ? 3000 + i : 0;
    children.push_back(std::move(variable));
  }
  (void)variables.ApplyVariables(1000, children, 0);
}

void PaintAndExpectOpaque(WorkspaceShell& shell, SoftwareCanvas& canvas, const char* what) {
  WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  const SDL_Color inside_pane = canvas.PixelAt(kWindowWidth - 40, kWindowHeight / 2);
  Expect(inside_pane.a == 255, what);
  Expect(WorkspaceShellTestAccess::LastPaintedDebugPaneWasVisible(shell),
         "the frame must actually reach the debug pane surface");
}

void TestDebugPanePaintsEverySurfaceWithContent() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);

  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 40);
  SeedVariables(shell, 40);
  for (int i = 0; i < 30; ++i) {
    WorkspaceShellTestAccess::AddDebugWatchExpressionForTest(shell,
                                                             "expr_" + std::to_string(i));
  }
  for (std::size_t line = 0; line < 30; ++line) {
    WorkspaceShellTestAccess::ToggleBreakpointForTest(shell, source, line);
  }

  Expect(WorkspaceShellTestAccess::DebugBreakpointRowCount(shell) > 0,
         "the breakpoints surface must have rows, or its paint proves nothing");
  Expect(WorkspaceShellTestAccess::DebugWatchRowCount(shell) > 0,
         "the watch surface must have rows, or its paint proves nothing");
  Expect(!WorkspaceShellTestAccess::DebugVariables(shell).Empty(),
         "the variables surface must have rows, or its paint proves nothing");

  const DebugPaneMode modes[] = {DebugPaneMode::CallStack, DebugPaneMode::Variables,
                                 DebugPaneMode::Watch, DebugPaneMode::Breakpoints};
  for (const DebugPaneMode mode : modes) {
    WorkspaceShellTestAccess::SetDebugPaneMode(shell, mode);
    PaintAndExpectOpaque(shell, canvas, "a painted debug pane surface should be opaque");
  }
}

void TestDebugPanePaintsEmptySurfaces() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);

  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);

  const DebugPaneMode modes[] = {DebugPaneMode::CallStack, DebugPaneMode::Variables,
                                 DebugPaneMode::Watch, DebugPaneMode::Breakpoints};
  for (const DebugPaneMode mode : modes) {
    WorkspaceShellTestAccess::SetDebugPaneMode(shell, mode);
    PaintAndExpectOpaque(shell, canvas, "an empty debug pane surface should still be opaque");
  }
}

void TestDebugPanePaintsWhileScrolledAndSelected() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);

  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 60);
  SeedVariables(shell, 60);
  for (int i = 0; i < 60; ++i) {
    WorkspaceShellTestAccess::AddDebugWatchExpressionForTest(shell,
                                                             "expr_" + std::to_string(i));
  }
  for (std::size_t line = 0; line < 60; ++line) {
    WorkspaceShellTestAccess::ToggleBreakpointForTest(shell, source, line);
  }

  const int visible_rows = WorkspaceShellTestAccess::DebugPaneVisibleRows(shell);
  Expect(visible_rows > 0, "the pane must have a measurable row budget");
  Expect(visible_rows < 60,
         "the fixture must overflow the pane, or the scrolled branch is never taken");

  WorkspaceShellTestAccess::SetDebugPaneMode(shell, DebugPaneMode::CallStack);
  WorkspaceShellTestAccess::DebugExecution(shell).focused_frame_index = 50;
  WorkspaceShellTestAccess::FocusDebugPaneCallStack(shell);
  PaintAndExpectOpaque(shell, canvas, "a scrolled call stack should paint");

  WorkspaceShellTestAccess::SetDebugPaneMode(shell, DebugPaneMode::Variables);
  WorkspaceShellTestAccess::DebugVariables(shell).SetSelectedRow(40);
  PaintAndExpectOpaque(shell, canvas, "a scrolled variables tree should paint");

  WorkspaceShellTestAccess::FocusDebugPaneWatch(shell);
  WorkspaceShellTestAccess::DebugWatch(shell).SetSelectedRow(50);
  PaintAndExpectOpaque(shell, canvas, "a scrolled watch list should paint");

  WorkspaceShellTestAccess::FocusDebugPaneBreakpoints(shell);
  PaintAndExpectOpaque(shell, canvas, "a focused breakpoints list should paint");
}

void TestDebugPanePaintsAtDegenerateWidths() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);

  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 20);
  SeedVariables(shell, 20);

  for (const float width : {1.0f, 12.0f, 60.0f, 2000.0f}) {
    WorkspaceShellTestAccess::SetDebugPaneWidth(shell, width);
    for (const DebugPaneMode mode : {DebugPaneMode::CallStack, DebugPaneMode::Variables,
                                     DebugPaneMode::Watch, DebugPaneMode::Breakpoints}) {
      WorkspaceShellTestAccess::SetDebugPaneMode(shell, mode);
      WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
    }
  }
}

workspace::RenderInvalidation NothingAnnounced() {
  workspace::RenderInvalidation redraw;
  redraw.rects.push_back(SDL_FRect{0.0f, 0.0f, 1.0f, 1.0f});
  return redraw;
}

void ExpectFreshPane(WorkspaceShell& shell, SoftwareCanvas& canvas, const std::string& what) {
  const auto pin = [&]() { WorkspaceShellTestAccess::HoldCaretLit(shell); };
  const auto diff =
      PaintAndDiffWithFullRepaint(shell, canvas, kWindowWidth, kWindowHeight, NothingAnnounced(), pin);
  Expect(diff.identical(), what + " should paint what a full repaint paints; " + DescribePixelDiff(diff));
}

void TestTheDebugPaneRepaintsWhatChangedWithNoDamageRequest() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);
  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 60);
  SeedVariables(shell, 12);
  WorkspaceShellTestAccess::SetDebugPaneMode(shell, DebugPaneMode::CallStack);
  shell.Render(canvas.renderer(), kWindowWidth, kWindowHeight);
  (void)shell.ConsumePendingRenderInvalidation();
  Expect(WorkspaceShellTestAccess::LastPaintedDebugPaneWasVisible(shell), "the pane is on screen");
  Expect(WorkspaceShellTestAccess::DebugPaneVisibleRows(shell) < 60, "the call stack overflows, so it has a scrollbar");

  auto& interaction = WorkspaceShellTestAccess::InteractionState_(shell);
  interaction.drag_target = workspace::DragTarget::DebugPaneScrollbar;
  ExpectFreshPane(shell, canvas, "the debug pane's thumb drag set with no damage request");
  interaction.drag_target = workspace::DragTarget::None;
  ExpectFreshPane(shell, canvas, "the debug pane's thumb drag ended with no damage request");

  WorkspaceShellTestAccess::DebugExecution(shell).frames[2].display_primary = "renamed_by_the_adapter";
  ExpectFreshPane(shell, canvas, "a frame relabelled by the adapter with no damage request");

  WorkspaceShellTestAccess::SetDebugPaneMode(shell, DebugPaneMode::Variables);
  shell.Render(canvas.renderer(), kWindowWidth, kWindowHeight);
  (void)shell.ConsumePendingRenderInvalidation();
  std::vector<dap::DapVariable> changed;
  for (int i = 0; i < 12; ++i) {
    dap::DapVariable variable;
    variable.name = "local_" + std::to_string(i);
    variable.value = i == 4 ? "changed by the step" : "0x" + std::to_string(i * 1234) + " <a long enough value to be clipped>";
    variable.type = "int";
    variable.variables_reference = (i % 3 == 0) ? 3000 + i : 0;
    changed.push_back(std::move(variable));
  }
  (void)WorkspaceShellTestAccess::DebugVariables(shell).ApplyVariables(1000, changed, 0);
  ExpectFreshPane(shell, canvas, "a variable's value rewritten by the adapter with no damage request");
}

void ExpectAnEditedValueTakesTheKeyboardAndThePointer(WorkspaceShell& shell, SoftwareCanvas& canvas,
                                                      workspace::DebugValueTreePane& pane, std::size_t row,
                                                      const std::string& where) {
  Expect(pane.BeginEdit(row), where + ": the row has a value to edit");
  pane.EditBuffer().SetText("");
  SDL_Event typed{};
  typed.type = SDL_EVENT_TEXT_INPUT;
  typed.text.text = "abcdef";
  (void)shell.HandleEvent(typed);
  Expect(pane.EditBuffer().text() == "abcdef", where + ": what is typed goes into the value: " + pane.EditBuffer().text());
  WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  const SDL_FRect field = WorkspaceShellTestAccess::EditedDebugValueField(shell);
  Expect(field.w > 0.0f, where + ": the field is shown");
  const float inset = workspace::ui::kGapM;
  for (const std::uint8_t clicks : {std::uint8_t{1}, std::uint8_t{2}}) {
    SDL_Event press = MouseButtonEvent(SDL_EVENT_MOUSE_BUTTON_DOWN, field.x + inset + 1.0f, field.y + field.h * 0.5f);
    press.button.clicks = clicks;
    (void)shell.HandleEvent(press);
    SDL_Event release = press;
    release.type = SDL_EVENT_MOUSE_BUTTON_UP;
    (void)shell.HandleEvent(release);
    Expect(pane.EditBuffer().text() == "abcdef", where + ": a click in the field keeps what was typed");
    Expect(pane.EditBuffer().HasSelection() == (clicks == 2),
           where + ": one click places the caret and two select the word");
    if (clicks == 1) {
      Expect(pane.EditBuffer().caret() == 0, where + ": the caret is where the click was");
    }
  }
  pane.CancelEdit();
  WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  Expect(WorkspaceShellTestAccess::EditedDebugValueField(shell).w == 0.0f, where + ": a field that ended takes no clicks");
}

void TestAValueBesideALongNameIsStillEditedInAField() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);
  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 3);
  SeedVariables(shell, 2);
  dap::DapVariable variable;
  variable.name = std::string(80, 'n');
  variable.value = "7";
  variable.type = "int";
  auto& variables = WorkspaceShellTestAccess::DebugVariables(shell);
  (void)variables.ApplyVariables(1000, {variable}, 0);
  WorkspaceShellTestAccess::SetDebugPaneMode(shell, DebugPaneMode::Variables);
  Expect(variables.BeginEdit(1), "the variable's value can be edited");
  WorkspaceShellTestAccess::RenderFrameWithRenderer(shell, canvas.renderer());
  Expect(WorkspaceShellTestAccess::EditedDebugValueField(shell).w >= 48.0f,
         "a name wider than the row leaves room for the field: " +
             std::to_string(WorkspaceShellTestAccess::EditedDebugValueField(shell).w));
}

void TestAnEditedDebugValueIsAnInputInEitherSection() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);
  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 3);
  SeedVariables(shell, 4);
  WorkspaceShellTestAccess::AddDebugWatchExpressionForTest(shell, "total");
  (void)WorkspaceShellTestAccess::DebugWatch(shell).ApplyEvaluate(0, dap::DapEvaluateResult{.result = "7", .type = "int"});

  WorkspaceShellTestAccess::FocusDebugPaneWatch(shell);
  ExpectAnEditedValueTakesTheKeyboardAndThePointer(shell, canvas, WorkspaceShellTestAccess::DebugWatch(shell), 0,
                                                   "Watch");
  WorkspaceShellTestAccess::SetDebugPaneMode(shell, DebugPaneMode::Variables);
  ExpectAnEditedValueTakesTheKeyboardAndThePointer(shell, canvas, WorkspaceShellTestAccess::DebugVariables(shell), 2,
                                                   "Variables");
}

std::vector<SDL_FRect> PaneDamageAfterPrepare(WorkspaceShell& shell, SoftwareCanvas& canvas, const std::string& what) {
  (void)shell.PrepareFrameOnce(canvas.renderer(), kWindowWidth, kWindowHeight);
  const workspace::RenderInvalidation prepared = shell.ConsumePendingRenderInvalidation();
  Expect(!prepared.full, what + " does not repaint the window");
  const SDL_FRect pane = WorkspaceShellTestAccess::CurrentLayout(shell).right_pane;
  std::vector<SDL_FRect> damaged;
  for (const SDL_FRect& rect : prepared.rects) {
    if (SDL_HasRectIntersectionFloat(&rect, &pane)) {
      damaged.push_back(rect);
    }
  }
  return damaged;
}

void TestAChangeInACollapsedDebugSectionRepaintsOnlyItsCount() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);
  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 12);
  SeedVariables(shell, 12);
  WorkspaceShellTestAccess::SetDebugPaneMode(shell, DebugPaneMode::CallStack);
  WorkspaceShellTestAccess::SetDebugPaneSectionCollapsed(shell, DebugPaneMode::Variables, true);
  shell.Render(canvas.renderer(), kWindowWidth, kWindowHeight);
  (void)shell.ConsumePendingRenderInvalidation();

  auto& variables = WorkspaceShellTestAccess::DebugVariables(shell);
  std::vector<dap::DapVariable> relabelled;
  for (int i = 0; i < 12; ++i) {
    dap::DapVariable variable;
    variable.name = "local_" + std::to_string(i);
    variable.value = "rewritten while collapsed";
    variable.type = "int";
    variable.variables_reference = (i % 3 == 0) ? 3000 + i : 0;
    relabelled.push_back(std::move(variable));
  }
  (void)variables.ApplyVariables(1000, relabelled, 0);
  Expect(PaneDamageAfterPrepare(shell, canvas, "a value rewritten in a collapsed section").empty(),
         "a collapsed section's rows are not painted, so their change repaints nothing in the pane");

  SeedVariables(shell, 13);
  const SDL_FRect header = WorkspaceShellTestAccess::DebugPaneSections(shell).Of(DebugPaneMode::Variables).header;
  const std::vector<SDL_FRect> damaged = PaneDamageAfterPrepare(shell, canvas, "a row added to a collapsed section");
  Expect(!damaged.empty(), "a collapsed section's count is painted, so a new row repaints its header");
  for (const SDL_FRect& rect : damaged) {
    Expect(rect.y >= header.y - 1.0f && rect.y + rect.h <= header.y + header.h + 1.0f,
           "and nothing but its header (damaged " + std::to_string(rect.x) + "," + std::to_string(rect.y) + " " +
               std::to_string(rect.w) + "x" + std::to_string(rect.h) + ")");
  }
}

bool HasInk(const SoftwareCanvas& canvas, const SDL_FRect& rect) {
  const int left = static_cast<int>(rect.x) + 1;
  const int top = static_cast<int>(rect.y) + 1;
  const int right = static_cast<int>(rect.x + rect.w) - 1;
  const int bottom = static_cast<int>(rect.y + rect.h) - 1;
  if (right <= left || bottom <= top) {
    return false;
  }
  const SDL_Color ground = canvas.PixelAt(left, top);
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      const SDL_Color pixel = canvas.PixelAt(x, y);
      if (pixel.r != ground.r || pixel.g != ground.g || pixel.b != ground.b) {
        return true;
      }
    }
  }
  return false;
}

std::size_t NamedRows(WorkspaceShell& shell, std::string_view prefix) {
  std::size_t count = 0;
  const util::JsonValue ui = WorkspaceShellTestAccess::ControlUi(shell);
  for (const util::JsonValue& entry : ui["elements"].AsArray()) {
    count += entry["name"].AsString().starts_with(prefix) ? 1 : 0;
  }
  return count;
}

std::string SectionLabel(WorkspaceShell& shell, std::string_view name) {
  const util::JsonValue ui = WorkspaceShellTestAccess::ControlUi(shell);
  for (const util::JsonValue& entry : ui["elements"].AsArray()) {
    if (entry["name"].AsString() == name) {
      return entry["label"].AsString();
    }
  }
  return {};
}

void TestAPausedSessionShowsTheStackAndTheVariablesTogether() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);
  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 6);
  SeedVariables(shell, 8);
  shell.Render(canvas.renderer(), kWindowWidth, kWindowHeight);
  (void)shell.ConsumePendingRenderInvalidation();

  const SDL_FRect pane = WorkspaceShellTestAccess::CurrentLayout(shell).right_pane;
  const workspace::DebugPaneSectionsLayout sections = WorkspaceShellTestAccess::DebugPaneSections(shell);
  const SDL_FRect stack = sections.Of(DebugPaneMode::CallStack).body;
  const SDL_FRect variables = sections.Of(DebugPaneMode::Variables).body;
  const std::size_t stack_rows = WorkspaceShellTestAccess::DebugExecution(shell).PanelRowCount();
  Expect(stack.h > 0.0f && stack.h <= pane.h * workspace::kDebugPaneBoundedSectionShare,
         "the call stack is open and holds no more than 30 % of the pane");
  Expect(variables.h > stack.h && variables.y >= stack.y + stack.h, "the variables take the rest, under it");
  Expect(sections.Of(DebugPaneMode::Watch).collapsed && sections.Of(DebugPaneMode::Breakpoints).collapsed &&
             sections.Of(DebugPaneMode::Breakpoints).header.y + sections.Of(DebugPaneMode::Breakpoints).header.h <=
                 pane.y + pane.h + 0.001f,
         "Watch and Breakpoints are collapsed headers at the foot of the pane");
  Expect(NamedRows(shell, "debug-row:callstack/") == stack_rows && NamedRows(shell, "debug-row:variables/") >= 8,
         "every call stack row and the frame's variables are listed at the same time (" +
             std::to_string(NamedRows(shell, "debug-row:callstack/")) + " of " + std::to_string(stack_rows) +
             " stack rows, " + std::to_string(NamedRows(shell, "debug-row:variables/")) + " variable rows, stack body " +
             std::to_string(stack.h) + " in a pane of " + std::to_string(pane.h) + ")");
  Expect(NamedRows(shell, "debug-row:watch/") == 0 && NamedRows(shell, "debug-row:breakpoints/") == 0,
         "a collapsed section lists no rows");
#if MICROIDE_HAS_SDL3_TTF
  Expect(HasInk(canvas, stack) && HasInk(canvas, variables), "both sections are painted in the same frame");
#endif

  Expect(SectionLabel(shell, "debug-section:variables").ends_with("frame_function_with_a_long_name_0"),
         "the Variables header names the selected frame");
  WorkspaceShellTestAccess::DebugExecution(shell).focused_frame_index = 1;
  ExpectFreshPane(shell, canvas, "another frame selected with no damage request");
  Expect(SectionLabel(shell, "debug-section:variables").ends_with("frame_function_with_a_long_name_1"),
         "selecting the second frame renames the Variables header after it");
}

void TestCollapsingAndExpandingDebugSectionsRepaintsWithNoDamageRequest() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  SoftwareCanvas canvas(kWindowWidth, kWindowHeight);
  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 60);
  SeedVariables(shell, 40);
  for (int i = 0; i < 5; ++i) {
    WorkspaceShellTestAccess::AddDebugWatchExpressionForTest(shell, "expr_" + std::to_string(i));
  }
  for (std::size_t line = 0; line < 40; ++line) {
    WorkspaceShellTestAccess::ToggleBreakpointForTest(shell, source, line);
  }
  shell.Render(canvas.renderer(), kWindowWidth, kWindowHeight);
  (void)shell.ConsumePendingRenderInvalidation();

  const DebugPaneMode steps[] = {DebugPaneMode::Watch,       DebugPaneMode::Breakpoints, DebugPaneMode::Variables,
                                 DebugPaneMode::CallStack,   DebugPaneMode::Watch,       DebugPaneMode::Breakpoints,
                                 DebugPaneMode::Variables,   DebugPaneMode::CallStack};
  for (const DebugPaneMode section : steps) {
    const bool collapsed =
        WorkspaceShellTestAccess::CurrentProjectState(shell).debug_pane.Collapsed(section);
    WorkspaceShellTestAccess::SetDebugPaneSectionCollapsed(shell, section, !collapsed);
    ExpectFreshPane(shell, canvas,
                    std::string(collapsed ? "expanding" : "collapsing") + " section " +
                        std::to_string(static_cast<int>(section)) + " with no damage request");
  }
}

void TestDebugPaneSectionHeadersInAShortPaneAreWholeOrAbsent() {
  const render::Theme theme = render::MakeDefaultTheme();
  SoftwareCanvas canvas(240, 200);
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer(), 1.0f, 1.0f);
  std::array<workspace::DebugPaneSectionContent, workspace::kDebugPaneSectionCount> content{};
  for (workspace::DebugPaneSectionContent& section : content) {
    section.rows = 3;
  }
  const bool recording = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  for (int height = 0; height <= 160; ++height) {
    const SDL_FRect pane{20.0f, 10.0f, 142.0f, static_cast<float>(height)};
    const workspace::DebugPaneSectionsLayout layout = workspace::ComputeDebugPaneSections(pane, 17.0f, content);
    (void)render::TakePaintOverruns();
    for (std::size_t i = 0; i < workspace::kDebugPaneSectionCount; ++i) {
      const SDL_FRect& header = layout.sections[i].header;
      Expect(header.h == 0.0f || header.h == workspace::ui::kControlHeight,
             "in a pane " + std::to_string(height) + " high a section header has its whole height or none (" +
                 std::to_string(header.h) + ")");
      Expect(header.y + header.h <= pane.y + pane.h, "and ends inside the pane");
      workspace::PaintDebugSectionHeader(
          canvas.renderer(), theme, text,
          workspace::DebugSectionHeaderPaint{.rect = header, .mode = workspace::DebugPaneSectionAt(i), .label = "Watch"});
    }
    Expect(render::TakePaintOverruns().empty(),
           "the headers of a pane " + std::to_string(height) + " high draw inside themselves (soak 388dadcc04ff)");
  }
  render::SetPaintOverrunRecording(recording);
}

void TestDebugPaneRowsOfAShortPaneStayInsideTheirSection() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path root = temp_dir.path() / "project";
  const std::filesystem::path source = MakeProject(root);
  WorkspaceShell shell;
  OpenDebugShell(shell, root, source);
  SeedCallStack(shell, source, 6);
  SeedVariables(shell, 8);
  for (const std::size_t line : {3u, 9u, 27u}) {
    WorkspaceShellTestAccess::ToggleBreakpointForTest(shell, source, line);
  }
  for (const DebugPaneMode mode : {DebugPaneMode::CallStack, DebugPaneMode::Variables, DebugPaneMode::Watch,
                                   DebugPaneMode::Breakpoints}) {
    WorkspaceShellTestAccess::SetDebugPaneSectionCollapsed(shell, mode, false);
  }
  const bool recording = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  std::size_t rows_checked = 0;
  for (int height = 150; height <= 520; height += 5) {
    const std::string at = "in a window " + std::to_string(height) + " high ";
    SoftwareCanvas canvas(kWindowWidth, height);
    WorkspaceShellTestAccess::SetWindowSize(shell, kWindowWidth, height);
    (void)render::TakePaintOverruns();
    shell.Render(canvas.renderer(), kWindowWidth, height);
    (void)shell.ConsumePendingRenderInvalidation();
    const std::vector<render::PaintOverrun> overruns = render::TakePaintOverruns();
    Expect(overruns.empty(), at + "the frame draws nothing outside its element (" +
                                 (overruns.empty() ? std::string() : std::string(overruns.front().element)) + ")");
    const workspace::DebugPaneSectionsLayout sections = WorkspaceShellTestAccess::DebugPaneSections(shell);
    const util::JsonValue ui = WorkspaceShellTestAccess::ControlUi(shell);
    for (const util::JsonValue& entry : ui["elements"].AsArray()) {
      const std::string& name = entry["name"].AsString();
      for (std::size_t i = 0; i < workspace::kDebugPaneSectionCount; ++i) {
        const workspace::DebugPaneSurfaceSpec* spec = workspace::FindDebugPaneSurface(workspace::DebugPaneSectionAt(i));
        if (spec == nullptr || !name.starts_with("debug-row:" + std::string(spec->id) + "/")) {
          continue;
        }
        const auto& rect = entry["rect"].AsArray();
        const SDL_FRect& body = sections.sections[i].body;
        const double top = rect[1].AsDouble();
        const double bottom = top + rect[3].AsDouble();
        Expect(top >= body.y - 0.5 && bottom <= body.y + body.h + 0.5,
               at + name + " (" + std::to_string(top) + " to " + std::to_string(bottom) + ") lies in its section's body (" +
                   std::to_string(body.y) + " to " + std::to_string(body.y + body.h) + ") (soak d395dc632fad)");
        ++rows_checked;
      }
    }
  }
  render::SetPaintOverrunRecording(recording);
  Expect(rows_checked > 100, "the sweep saw rows to check (" + std::to_string(rows_checked) + ")");
}

using GlyphPaint = void (*)(SDL_Renderer*, const SDL_FRect&, SDL_Color);

std::size_t GlyphSlotDifferences(DebugPaneMode mode, GlyphPaint expected) {
  const render::Theme theme = render::MakeDefaultTheme();
  const SDL_FRect header{0.0f, 0.0f, 240.0f, workspace::ui::kRowHeight};
  const SDL_FRect slot = workspace::DebugSectionHeaderGlyphRect(header);
  SoftwareCanvas painted(240, static_cast<int>(header.h));
  SoftwareCanvas reference(240, static_cast<int>(header.h));
  render::TextRenderer text;
  text.EnsureInitialized(painted.renderer(), 1.0f, 1.0f);
  workspace::PaintDebugSectionHeader(painted.renderer(), theme, text,
                                     workspace::DebugSectionHeaderPaint{.rect = header, .mode = mode});
  render::FillRect(reference.renderer(), slot, theme.surface_raised);
  expected(reference.renderer(), slot, theme.text_secondary);
  std::size_t differences = 0;
  for (int y = static_cast<int>(slot.y) + 1; y < static_cast<int>(slot.y + slot.h); ++y) {
    for (int x = static_cast<int>(slot.x); x < static_cast<int>(slot.x + slot.w); ++x) {
      const SDL_Color a = painted.PixelAt(x, y);
      const SDL_Color b = reference.PixelAt(x, y);
      differences += a.r != b.r || a.g != b.g || a.b != b.b ? 1 : 0;
    }
  }
  return differences;
}

void TestWatchAndBreakpointsHeadersDrawTheEyeAndTheOctagon() {
  using namespace microide::workspace::detail;
  Expect(GlyphSlotDifferences(DebugPaneMode::Watch, DrawWatchGlyph) == 0,
         "the Watch section header draws the eye glyph");
  Expect(GlyphSlotDifferences(DebugPaneMode::Breakpoints, DrawBreakpointGlyph) == 0,
         "the Breakpoints section header draws the octagon glyph");
  Expect(GlyphSlotDifferences(DebugPaneMode::Watch, DrawSearchGlyph) > 0,
         "and the comparison tells the eye from the search glyph it replaced");
}

}

void RegisterDebugPaneRenderTests(std::vector<TestCase>& tests) {
  AddTest(tests, "DebugPaneRender/WatchAndBreakpointsHeadersDrawTheEyeAndTheOctagon",
          TestWatchAndBreakpointsHeadersDrawTheEyeAndTheOctagon);
  AddTest(tests, "DebugPaneRender/PaintsEverySurfaceWithContent",
          TestDebugPanePaintsEverySurfaceWithContent);
  AddTest(tests, "DebugPaneRender/PaintsEmptySurfaces", TestDebugPanePaintsEmptySurfaces);
  AddTest(tests, "DebugPaneRender/PaintsWhileScrolledAndSelected",
          TestDebugPanePaintsWhileScrolledAndSelected);
  AddTest(tests, "DebugPaneRender/PaintsAtDegenerateWidths",
          TestDebugPanePaintsAtDegenerateWidths);
  AddTest(tests, "DebugPaneRender/RepaintsWhatChangedWithNoDamageRequest",
          TestTheDebugPaneRepaintsWhatChangedWithNoDamageRequest);
  AddTest(tests, "DebugPaneRender/APausedSessionShowsTheStackAndTheVariablesTogether",
          TestAPausedSessionShowsTheStackAndTheVariablesTogether);
  AddTest(tests, "DebugPaneRender/CollapsingAndExpandingSectionsRepaintsWithNoDamageRequest",
          TestCollapsingAndExpandingDebugSectionsRepaintsWithNoDamageRequest);
  AddTest(tests, "DebugPaneRender/RowsOfAShortPaneStayInsideTheirSection",
          TestDebugPaneRowsOfAShortPaneStayInsideTheirSection);
  AddTest(tests, "DebugPaneRender/SectionHeadersInAShortPaneAreWholeOrAbsent",
          TestDebugPaneSectionHeadersInAShortPaneAreWholeOrAbsent);
  AddTest(tests, "DebugPaneRender/AChangeInACollapsedSectionRepaintsOnlyItsCount",
          TestAChangeInACollapsedDebugSectionRepaintsOnlyItsCount);
  AddTest(tests, "DebugPaneRender/AValueBesideALongNameIsStillEditedInAField",
          TestAValueBesideALongNameIsStillEditedInAField);
  AddTest(tests, "DebugPaneRender/AnEditedValueIsAnInputInEitherSection",
          TestAnEditedDebugValueIsAnInputInEitherSection);
}

}
