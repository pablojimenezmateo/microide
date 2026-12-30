#include "TestSupport.h"
#include "util/Log.h"
#include "util/Parse.h"
#include "TestSupportSdl.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <algorithm>
#include <tuple>
#include <thread>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "app/Application.h"
#include "app/AppStartupOptions.h"
#include "app/ApplicationPresentationCache.h"
#include "app/EventDrainBudget.h"
#include "app/IdleWaitStrategy.h"
#include "app/LostWakeRelay.h"
#include "app/RedrawTraceAccumulator.h"
#include "app/RedrawVerifier.h"
#include "app/SceneTexturePresenter.h"
#include "app/SdlWaker.h"
#include "workspace/shell/WorkspaceShellTestAccess.h"

namespace microide::tests {

struct ApplicationTestAccess {
  static bool Initialize(app::Application& application) { return application.Initialize(); }
  static void Render(app::Application& application, std::vector<SDL_FRect> dirty_rects = {}) {
    application.Render(std::move(dirty_rects));
  }
  static void Shutdown(app::Application& application) { application.Shutdown(); }

  static bool Initialized(const app::Application& application) { return application.initialized_; }
  static SDL_Window* Window(const app::Application& application) { return application.window_; }
  static SDL_Renderer* Renderer(const app::Application& application) {
    return application.renderer_;
  }
  static bool SceneValid(const app::Application& application) {
    return application.scene_texture_.valid();
  }
  static bool FirstRenderComplete(const app::Application& application) {
    return application.first_render_complete_;
  }
  static workspace::WorkspaceShell::EventResult HandleEvent(app::Application& application,
                                                            const SDL_Event& event) {
    return application.HandleEvent(event);
  }
  static bool RunningAfterAScheduledWake(app::Application& application) {
    application.running_ = true;
    (void)application.HandleScheduledWake();
    return application.running_;
  }
  static void InvalidateScene(app::Application& application) {
    application.scene_texture_.Invalidate();
  }
  static void RenderWithReason(app::Application& application,
                               std::vector<SDL_FRect> dirty_rects,
                               const char* reason) {
    application.Render(std::move(dirty_rects), reason);
  }
  static void RenderInvalidation(app::Application& application, const workspace::RenderInvalidation& redraw,
                                 const char* reason) {
    if (redraw.full || !redraw.rects.empty()) {
      application.Render(redraw.full ? std::vector<SDL_FRect>{}
                                     : std::vector<SDL_FRect>(redraw.rects.begin(), redraw.rects.end()),
                         reason);
    } else if (redraw.frame) {
      application.Render({}, reason, true);
    }
  }
  static workspace::WorkspaceShell& Shell(app::Application& application) {
    return application.workspace_shell_;
  }
  static app::RedrawVerifier& Verifier(app::Application& application) {
    return application.redraw_verifier_;
  }
  static void CorruptScene(app::Application& application, const SDL_FRect& rect) {
    SDL_Renderer* renderer = application.renderer_;
    Expect(SDL_SetRenderTarget(renderer, application.scene_texture_.texture()),
           "binding the scene texture to corrupt it");
    SDL_SetRenderClipRect(renderer, nullptr);
    SDL_SetRenderDrawColor(renderer, 255, 0, 255, 255);
    SDL_RenderFillRect(renderer, &rect);
    Expect(SDL_SetRenderTarget(renderer, nullptr), "unbinding the corrupted scene texture");
  }
};

namespace {

using microide::app::CanReuseCachedPresentationState;
using microide::app::ChooseIdleWait;
using microide::app::IdleWaitMode;
using microide::app::RedrawFrameStats;
using microide::app::RedrawTraceAccumulator;
using WindowPresentationState = microide::workspace::WorkspaceShell::WindowPresentationState;
using IdleWaitState = microide::workspace::WorkspaceShell::IdleWaitState;
using IdleHint = microide::workspace::WorkspaceShell::IdleHint;

void TestPresentationCacheReusedWhenUiScaleMatches() {
  const std::optional<WindowPresentationState> cached = WindowPresentationState{
      .logical_width = 1200,
      .logical_height = 800,
      .scale_x = 1.25f,
      .scale_y = 1.25f,
  };
  Expect(CanReuseCachedPresentationState(false, cached, 1.25f, 1.25f),
         "presentation cache should be reusable when the ui scale matches");
}

void TestPresentationCacheInvalidatedWhenUiScaleChanges() {
  const std::optional<WindowPresentationState> cached = WindowPresentationState{
      .logical_width = 1200,
      .logical_height = 800,
      .scale_x = 1.25f,
      .scale_y = 1.25f,
  };
  Expect(!CanReuseCachedPresentationState(false, cached, 1.0f, 1.25f),
         "presentation cache should be bypassed when the ui scale changes without a window event");
}

void TestChooseIdleWaitMapsHints() {
  const auto full = ChooseIdleWait(IdleWaitState{.hint = IdleHint::Full});
  Expect(full.mode == IdleWaitMode::Poll, "Full hint should poll without blocking");

  const auto idle = ChooseIdleWait(IdleWaitState{.hint = IdleHint::Idle});
  Expect(idle.mode == IdleWaitMode::Wait, "Idle hint should block on SDL_WaitEvent");

  const auto caret =
      ChooseIdleWait(IdleWaitState{.hint = IdleHint::CaretOnly, .caret_remaining_ms = 250});
  Expect(caret.mode == IdleWaitMode::WaitTimeout, "CaretOnly hint should wait with a timeout");
  Expect(caret.timeout_ms == 250, "CaretOnly timeout should pass through the remaining ms");

  const auto caret_zero =
      ChooseIdleWait(IdleWaitState{.hint = IdleHint::CaretOnly, .caret_remaining_ms = 0});
  Expect(caret_zero.timeout_ms == 1,
         "CaretOnly should clamp a zero timeout to 1ms so the loop never busy-spins");
}

void TestATimedWaitAnEventEndsKeepsItsDeadline() {
  using microide::app::IdleWaitDecision;
  using microide::app::OwedWakeDeadline;
  const IdleWaitDecision timed{.mode = IdleWaitMode::WaitTimeout, .timeout_ms = 40};
  Expect(OwedWakeDeadline(std::nullopt, timed, 1000, true) == std::optional<Uint64>{1040},
         "an event that ends a timed wait leaves its deadline owed");
  Expect(!OwedWakeDeadline(std::nullopt, timed, 1000, false).has_value(),
         "a wait that timed out ran the wake: nothing is owed");
  Expect(OwedWakeDeadline(std::optional<Uint64>{1010}, timed, 1000, true) == std::optional<Uint64>{1010},
         "an earlier owed deadline stays: a later wait does not push it back");
  Expect(OwedWakeDeadline(std::optional<Uint64>{1010}, timed, 1000, false) == std::nullopt,
         "a timed-out wait settles an owed deadline too");
  Expect(!OwedWakeDeadline(std::nullopt, IdleWaitDecision{.mode = IdleWaitMode::Wait}, 1000, true).has_value(),
         "an untimed wait owes no wake");
  Expect(!OwedWakeDeadline(std::nullopt, IdleWaitDecision{.mode = IdleWaitMode::Poll}, 1000, true).has_value(),
         "a poll (a redraw pending) owes no wake");
  Expect(OwedWakeDeadline(std::optional<Uint64>{1010}, IdleWaitDecision{.mode = IdleWaitMode::Poll}, 1000, true) ==
             std::optional<Uint64>{1010},
         "a poll an event ends keeps a deadline already owed");
}

void TestALateWakeIsDescribed() {
  using microide::app::DescribeLateWake;
  using microide::app::SdlWakeCounts;
  const SdlWakeCounts before{.pushes = 10, .nudges = 2};
  Expect(!DescribeLateWake(3000, true, 3000, before, before, false, 0).has_value(),
         "a long wait nothing tried to wake is ordinary");
  Expect(!DescribeLateWake(4, true, 3000, before, SdlWakeCounts{.pushes = 11, .nudges = 2}, true, 0x8001).has_value(),
         "a long wait a late wake ended promptly is ordinary: only the time the wake was owed counts");
  Expect(!DescribeLateWake(5, false, 0, before, SdlWakeCounts{.pushes = 11, .nudges = 2}, true, 0x8001).has_value(),
         "a wake that ended the wait promptly is ordinary");
  const auto late = DescribeLateWake(3010, true, 3000, before, SdlWakeCounts{.pushes = 11, .nudges = 3}, false, 0);
  Expect(late.has_value() && late->find("woke 3010 ms after its first wake (timeout 3000 ms) with 1 wake(s) pushed during it "
                                        "and 1 relay nudge(s); ended by its timeout") != std::string::npos,
         "a late wait says how late, how many wakes and nudges, and what ended it: " + late.value_or(""));
}

void TestEventDrainBudgetYieldsOnlyWithPendingRedraw() {
  using microide::app::ShouldYieldEventDrain;
  using microide::app::kMaxEventsPerDrain;

  Expect(!ShouldYieldEventDrain(kMaxEventsPerDrain + 1000, false),
         "with no pending redraw the drain never yields (idle input still fully drains)");
  Expect(!ShouldYieldEventDrain(kMaxEventsPerDrain - 1, true),
         "under the budget the drain continues even with a pending redraw");
  Expect(ShouldYieldEventDrain(kMaxEventsPerDrain, true),
         "at the budget with a pending redraw the drain yields to render");
  Expect(ShouldYieldEventDrain(kMaxEventsPerDrain + 1, true),
         "past the budget with a pending redraw the drain yields to render");
}

void TestRedrawTraceAccumulatorCountsAndFlushes() {
  RedrawTraceAccumulator accumulator;
  accumulator.Configure(true, false);

  const RedrawFrameStats full_frame{
      .full_redraw = true, .dirty_rect_count = 0, .rendered_clip_count = 0, .reason = "full"};
  const RedrawFrameStats partial_frame{
      .full_redraw = false, .dirty_rect_count = 3, .rendered_clip_count = 2, .reason = "partial"};

  accumulator.Record(full_frame);
  accumulator.Record(partial_frame);
  accumulator.Record(partial_frame);
  Expect(accumulator.frames() == 3, "every recorded frame should be counted");
  Expect(accumulator.full_frames() == 1, "full frames should be tallied separately");
  Expect(accumulator.partial_frames() == 2, "partial frames should be tallied separately");

  for (Uint64 i = accumulator.frames(); i < RedrawTraceAccumulator::kLogInterval; ++i) {
    accumulator.Record(full_frame);
  }
  Expect(accumulator.frames() == 0, "the accumulator should reset after flushing at the interval");
}

void TestRedrawTraceFrameLinesCarryTheMonotonicClock() {
  static std::string captured;
  captured.clear();
  SDL_LogOutputFunction previous = nullptr;
  void* previous_data = nullptr;
  SDL_GetLogOutputFunction(&previous, &previous_data);
  SDL_SetLogOutputFunction([](void*, int, SDL_LogPriority, const char* message) { captured = message; }, nullptr);
  RedrawTraceAccumulator accumulator;
  accumulator.Configure(false, true);
  const double before = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  accumulator.Record(RedrawFrameStats{.full_redraw = true, .reason = "full", .event_type = SDL_EVENT_KEY_DOWN});
  const double after = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  SDL_SetLogOutputFunction(previous, previous_data);
  const std::size_t at = captured.find(" mono=");
  Expect(at != std::string::npos, "the frame line carries the monotonic clock: " + captured);
  Expect(captured.find(" event=") < at, "after the event, the line's last field: " + captured);
  const double mono = std::stod(captured.substr(at + 6));
  Expect(mono >= before - 0.001 && mono <= after + 0.001,
         "on the clock the QA driver stamps its rows with (CLOCK_MONOTONIC): " + captured);
}

void TestRedrawTraceFrameLinesCarryTheFramesOwnCpuTime() {
  static std::string captured;
  captured.clear();
  SDL_LogOutputFunction previous = nullptr;
  void* previous_data = nullptr;
  SDL_GetLogOutputFunction(&previous, &previous_data);
  SDL_SetLogOutputFunction([](void*, int, SDL_LogPriority, const char* message) { captured = message; }, nullptr);
  RedrawTraceAccumulator accumulator;
  Expect(accumulator.ThreadCpuMsWhenVerbose() == 0.0, "a frame nobody traces reads no clock");
  accumulator.Configure(false, true);
  const double started = accumulator.ThreadCpuMsWhenVerbose();
  volatile std::uint64_t spun = 0;
  while (accumulator.ThreadCpuMsWhenVerbose() - started < 2.0) {
    spun = spun + 1;
  }
  accumulator.Record(RedrawFrameStats{.full_redraw = true, .reason = "full", .present_ns = 3'000'000, .own_cpu_ms = 12.5});
  SDL_SetLogOutputFunction(previous, previous_data);
  Expect(captured.ends_with(" present=3.00 cpu=12.50"),
         "the frame line ends with the CPU time of the frame's own work: " + captured);
}

void TestRedrawTraceAccumulatorIgnoresFramesWhenDisabled() {
  RedrawTraceAccumulator accumulator;
  accumulator.Record(RedrawFrameStats{.full_redraw = true, .reason = "full"});
  Expect(accumulator.frames() == 0,
         "a disabled accumulator should not tally frames");
}

struct HeadlessHomeGuard {
  explicit HeadlessHomeGuard(const std::filesystem::path& root)
      : home(root / "home"),
        config(root / "config"),
        state(root / "state"),
        scoped_home("HOME", (std::filesystem::create_directories(home), home.string())),
        scoped_config("XDG_CONFIG_HOME",
                      (std::filesystem::create_directories(config), config.string())),
        scoped_state("XDG_STATE_HOME",
                     (std::filesystem::create_directories(state), state.string())),
        scoped_localappdata("LOCALAPPDATA", state.string()),
        scoped_appdata("APPDATA", config.string()) {}

  std::filesystem::path home;
  std::filesystem::path config;
  std::filesystem::path state;
  ScopedEnvVar scoped_home;
  ScopedEnvVar scoped_config;
  ScopedEnvVar scoped_state;
  ScopedEnvVar scoped_localappdata;
  ScopedEnvVar scoped_appdata;
};

app::AppStartupOptions HeadlessStartupOptions() {
  app::AppStartupOptions options;
  options.quick_exit_on_shutdown = false;
  options.handle_termination_signals = false;
  options.disable_plugins = true;
  options.safe_mode = true;
  return options;
}

void TestHeadlessInitializeAndShutdownTearsDownCleanly() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  app::Application application(HeadlessStartupOptions());
  Expect(!ApplicationTestAccess::Initialized(application),
         "a freshly constructed application should report not initialized");

  Expect(ApplicationTestAccess::Initialize(application),
         "headless Initialize() should succeed under the dummy video driver");
  Expect(ApplicationTestAccess::Initialized(application),
         "Initialize() should mark the application initialized");
  Expect(ApplicationTestAccess::Window(application) != nullptr,
         "Initialize() should create the SDL window");
  Expect(ApplicationTestAccess::Renderer(application) != nullptr,
         "Initialize() should create the SDL renderer");

  ApplicationTestAccess::Shutdown(application);
  Expect(!ApplicationTestAccess::Initialized(application),
         "Shutdown() should clear the initialized flag");
  Expect(ApplicationTestAccess::Window(application) == nullptr,
         "Shutdown() should destroy and null the SDL window");
  Expect(ApplicationTestAccess::Renderer(application) == nullptr,
         "Shutdown() should destroy and null the SDL renderer");

  ApplicationTestAccess::Shutdown(application);
  Expect(!ApplicationTestAccess::Initialized(application),
         "a second Shutdown() should remain a clean no-op");
}

void TestAQuitThatBecomesDueOnAScheduledWakeEndsTheLoop() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());
  app::Application application(HeadlessStartupOptions());
  Expect(ApplicationTestAccess::Initialize(application), "headless Initialize() should succeed");
  Expect(ApplicationTestAccess::RunningAfterAScheduledWake(application), "a wake with no quit asked for runs on");
  ApplicationTestAccess::Shell(application).RequestQuit();
  Expect(!ApplicationTestAccess::RunningAfterAScheduledWake(application),
         "a quit whose last save landed on a wake needs no further event to end the loop");
  ApplicationTestAccess::Shutdown(application);
}

void TestInitializeEnablesFocusClickThrough() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  app::Application application(HeadlessStartupOptions());
  Expect(ApplicationTestAccess::Initialize(application),
         "headless Initialize() should succeed under the dummy video driver");

  const char* hint = SDL_GetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH);
  Expect(hint != nullptr && std::string_view(hint) == "1",
         "Initialize() should enable SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH");

  ApplicationTestAccess::Shutdown(application);
}

void TestTwoClicksOnAdjacentLinesAreNoDoubleClick() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  app::Application application(HeadlessStartupOptions());
  Expect(ApplicationTestAccess::Initialize(application), "headless Initialize() should succeed");

  const char* hint = SDL_GetHint(SDL_HINT_MOUSE_DOUBLE_CLICK_RADIUS);
  const std::optional<int> radius = hint != nullptr ? util::ParseInt(hint) : std::nullopt;
  Expect(radius.has_value() && *radius > 0 && *radius < 12,
         "a second press only counts with the first when it is nearer than the next text line");

  ApplicationTestAccess::Shutdown(application);
}

void TestInitializeKeepsTheSelfDrawnWindowOffLibdecor() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  app::Application application(HeadlessStartupOptions());
  Expect(ApplicationTestAccess::Initialize(application),
         "headless Initialize() should succeed under the dummy video driver");

  const char* hint = SDL_GetHint(SDL_HINT_VIDEO_WAYLAND_ALLOW_LIBDECOR);
  Expect(hint != nullptr && std::string_view(hint) == "0",
         "the borderless window draws its own title bar, so on Wayland it is a plain xdg-shell "
         "toplevel: Initialize() should set SDL_HINT_VIDEO_WAYLAND_ALLOW_LIBDECOR to 0");

  ApplicationTestAccess::Shutdown(application);
}

void TestHeadlessRendersRetainedSceneFrame() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  const std::filesystem::path project = temp_dir.path() / "project";
  std::filesystem::create_directories(project);
  app::AppStartupOptions options = HeadlessStartupOptions();
  options.project_path = project;

  app::Application application(options);
  Expect(ApplicationTestAccess::Initialize(application),
         "headless Initialize() with a project should succeed");
  Expect(!ApplicationTestAccess::FirstRenderComplete(application),
         "no frame should be presented before the first Render()");

  ApplicationTestAccess::Render(application);
  Expect(ApplicationTestAccess::FirstRenderComplete(application),
         "the first Render() should mark the frame presented");
  Expect(ApplicationTestAccess::SceneValid(application),
         "a full headless frame should populate and validate the retained scene texture");

  ApplicationTestAccess::Render(application, {SDL_FRect{0.0f, 0.0f, 64.0f, 64.0f}});
  Expect(ApplicationTestAccess::SceneValid(application),
         "a partial headless frame should keep the retained scene texture valid");

  ApplicationTestAccess::Shutdown(application);
  Expect(ApplicationTestAccess::Renderer(application) == nullptr,
         "Shutdown() after rendering should destroy the renderer and scene texture");
}

void TestSceneTextureSurvivesScaledLogicalPresentation() {
  EnsureDummySdlVideoInitialized();
  SDL_Window* window = SDL_CreateWindow("scene-texture-scale", 320, 200, SDL_WINDOW_HIDDEN);
  Expect(window != nullptr, "the dummy driver should create a window");
  SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
  Expect(renderer != nullptr, "the dummy driver should create a renderer");

  int output_width = 0;
  int output_height = 0;
  Expect(SDL_GetRenderOutputSize(renderer, &output_width, &output_height) && output_width > 0,
         "the renderer should report a pixel output size");

  const app::RenderPresentation half{.logical_width = output_width / 2,
                                     .logical_height = output_height / 2,
                                     .scale_x = 2.0f,
                                     .scale_y = 2.0f};
  Expect(app::ApplyRenderPresentation(renderer, half), "the window view should accept a scaled presentation");

  app::SceneTexturePresenter presenter;
  Expect(presenter.Ensure(renderer, half),
         "the scene texture must be created when the logical size is not the pixel size");
  Expect(presenter.pixel_width() == output_width && presenter.pixel_height() == output_height,
         "the scene texture must be sized in device pixels, not logical units");

  Expect(SDL_SetRenderTarget(renderer, presenter.texture()), "binding the scene target");
  presenter.ApplyRenderTargetPresentation(renderer);
  float target_scale_x = 0.0f;
  float target_scale_y = 0.0f;
  Expect(SDL_GetRenderScale(renderer, &target_scale_x, &target_scale_y), "the scene target reports its scale");
  Expect(target_scale_x == 2.0f && target_scale_y == 2.0f, "the scene target must carry the window's exact scale");
  Expect(SDL_SetRenderTarget(renderer, nullptr), "unbinding the scene target");

  presenter.MarkValid();
  SDL_Texture* before = presenter.texture();
  const app::RenderPresentation unscaled{.logical_width = output_width, .logical_height = output_height};
  Expect(presenter.Ensure(renderer, unscaled), "a scale change should keep the scene texture usable");
  Expect(presenter.texture() == before, "a scale change must not reallocate a correctly sized drawable");
  Expect(!presenter.valid(), "a scale change must invalidate the retained content");

  presenter.Destroy();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
}

void TestARenderDeviceEventIsLoggedAndRepaintsTheWindow() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());
  const std::filesystem::path project = temp_dir.path() / "project";
  std::filesystem::create_directories(project);
  app::AppStartupOptions options = HeadlessStartupOptions();
  options.project_path = project;
  app::Application application(options);
  Expect(ApplicationTestAccess::Initialize(application), "headless Initialize() should succeed");
  std::vector<std::string> logged;
  util::SetLogSink([&logged](std::string_view line) { logged.emplace_back(line); });
  for (const auto& [type, name, repaints] : {std::tuple{SDL_EVENT_RENDER_TARGETS_RESET, "targets reset", true},
                                             std::tuple{SDL_EVENT_RENDER_DEVICE_RESET, "device reset", true},
                                             std::tuple{SDL_EVENT_RENDER_DEVICE_LOST, "device lost", false}}) {
    SDL_Event event{};
    event.type = type;
    logged.clear();
    const auto result = ApplicationTestAccess::HandleEvent(application, event);
    Expect(result.handled, std::string(name) + " is handled");
    Expect(!repaints || result.redraw.full, std::string(name) + ": what the renderer kept is gone, so all of it is painted again");
    Expect(std::any_of(logged.begin(), logged.end(),
                       [name](const std::string& line) { return line.find(std::string("microide render: ") + name) != std::string::npos; }),
           std::string(name) + " says so in the log: a crash after it is otherwise unexplained");
  }
  util::SetLogSink(nullptr);
}

void TestTheTexturesOfALostDeviceAreDropped() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());
  const std::filesystem::path project = temp_dir.path() / "project";
  std::filesystem::create_directories(project);
  app::AppStartupOptions options = HeadlessStartupOptions();
  options.project_path = project;
  app::Application application(options);
  Expect(ApplicationTestAccess::Initialize(application), "headless Initialize() should succeed");
  ApplicationTestAccess::Render(application);
  workspace::WorkspaceShell& shell = ApplicationTestAccess::Shell(application);
  render::SurfaceTextureCache& pictures = workspace::WorkspaceShell::TestAccess::RasterCache(shell);
  std::promise<void> decoded;
  pictures.Request(7, render::SurfaceTextureCache::RasterFormat::Rgba8, std::vector<std::byte>(16, std::byte{0x40}), 2,
                   2);
  workspace::WorkspaceShell::TestAccess::MediaExecutor(shell).Post([&decoded] { decoded.set_value(); });
  decoded.get_future().wait();
  pictures.Upload(ApplicationTestAccess::Renderer(application));
  Expect(pictures.cached_count() == 1, "fixture: a picture has a texture");
  const std::size_t text_generation = workspace::WorkspaceShell::TestAccess::ChromeText(shell).MetricsGeneration();

  SDL_Event event{};
  event.type = SDL_EVENT_RENDER_TARGETS_RESET;
  (void)ApplicationTestAccess::HandleEvent(application, event);
  Expect(pictures.cached_count() == 1, "a target reset costs the targets alone");
  event.type = SDL_EVENT_RENDER_DEVICE_RESET;
  (void)ApplicationTestAccess::HandleEvent(application, event);
  Expect(pictures.cached_count() == 0, "the picture's texture went away with the device");
  Expect(workspace::WorkspaceShell::TestAccess::ChromeText(shell).MetricsGeneration() != text_generation,
         "and so did every texture that holds text");
}

void TestExposeRePresentsRetainedSceneInsteadOfRerendering() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  const std::filesystem::path project = temp_dir.path() / "project";
  std::filesystem::create_directories(project);
  app::AppStartupOptions options = HeadlessStartupOptions();
  options.project_path = project;

  app::Application application(options);
  Expect(ApplicationTestAccess::Initialize(application), "headless Initialize() should succeed");
  ApplicationTestAccess::Render(application);
  Expect(ApplicationTestAccess::SceneValid(application),
         "the first frame should populate the retained scene texture");

  SDL_Event exposed{};
  exposed.type = SDL_EVENT_WINDOW_EXPOSED;
  const auto exposed_result = ApplicationTestAccess::HandleEvent(application, exposed);
  Expect(exposed_result.handled, "an expose should be handled");
  Expect(!exposed_result.redraw.full,
         "an expose with a valid retained scene should not force a full redraw");
  Expect(exposed_result.redraw.rects.size() == 1,
         "an expose should ask for the minimal damage rect that triggers a present");

  SDL_Event shown{};
  shown.type = SDL_EVENT_WINDOW_SHOWN;
  Expect(!ApplicationTestAccess::HandleEvent(application, shown).redraw.full,
         "window-shown should take the same present-only path as an expose");

  ApplicationTestAccess::InvalidateScene(application);
  Expect(ApplicationTestAccess::HandleEvent(application, exposed).redraw.full,
         "an expose with no valid retained scene should fall back to a full redraw");

  ApplicationTestAccess::Render(application);
  Expect(ApplicationTestAccess::SceneValid(application), "the scene should be valid again");
  SDL_Event scale_changed{};
  scale_changed.type = SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
  Expect(ApplicationTestAccess::HandleEvent(application, scale_changed).redraw.full,
         "a display-scale change should still force a full redraw");

  ApplicationTestAccess::Shutdown(application);
}

void TestRedrawVerifierReportsOnlyStaleFrames() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  const std::filesystem::path project = temp_dir.path() / "project";
  std::filesystem::create_directories(project);
  app::AppStartupOptions options = HeadlessStartupOptions();
  options.project_path = project;

  app::Application application(options);
  Expect(ApplicationTestAccess::Initialize(application), "headless Initialize() should succeed");
  app::RedrawVerifier& verifier = ApplicationTestAccess::Verifier(application);
  Expect(!verifier.enabled(), "the verifier should be off without MICROIDE_QA_VERIFY_REDRAW");
  verifier.Configure(true);

  ApplicationTestAccess::Render(application);
  Expect(verifier.verified_frame_count() == 0, "a full frame should not be compared");

  ApplicationTestAccess::RenderWithReason(application, {SDL_FRect{0.0f, 0.0f, 64.0f, 64.0f}},
                                          "test-correct");
  Expect(verifier.verified_frame_count() == 1, "a partial frame should be compared");
  Expect(verifier.stale_frame_count() == 0,
         "a partial frame over a correct retained scene should not be reported");

  const SDL_FRect stale{200.0f, 120.0f, 10.0f, 6.0f};
  ApplicationTestAccess::CorruptScene(application, stale);
  ApplicationTestAccess::RenderWithReason(application, {SDL_FRect{0.0f, 0.0f, 64.0f, 64.0f}},
                                          "test-stale");
  Expect(verifier.verified_frame_count() == 2, "the second partial frame should be compared");
  Expect(verifier.stale_frame_count() == 1,
         "a partial frame that leaves stale pixels should be reported exactly once");
  const std::string& report = verifier.last_report();
  Expect(report.starts_with("QA-STALE "), "the report should carry the QA-STALE prefix");
  Expect(report.find("reason=test-stale") != std::string::npos,
         "the report should name the frame's redraw reason");
  Expect(report.find("pixels=60 bbox=200,120,10,6") != std::string::npos,
         "the report should name the stale region");
  Expect(report.find("clips=") != std::string::npos, "the report should name the frame's clips");

  ApplicationTestAccess::RenderWithReason(application, {SDL_FRect{190.0f, 110.0f, 40.0f, 30.0f}},
                                          "test-repair");
  Expect(verifier.verified_frame_count() == 3 && verifier.stale_frame_count() == 1,
         "a partial frame that repaints the stale region should be quiet");

  ApplicationTestAccess::Shutdown(application);
}

void TestRedrawVerifierChecksAFrameThatDerivedNoDamage() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  const std::filesystem::path project = temp_dir.path() / "project";
  std::filesystem::create_directories(project);
  app::AppStartupOptions options = HeadlessStartupOptions();
  options.project_path = project;

  app::Application application(options);
  Expect(ApplicationTestAccess::Initialize(application), "headless Initialize() should succeed");
  app::RedrawVerifier& verifier = ApplicationTestAccess::Verifier(application);
  verifier.Configure(true);
  workspace::RenderInvalidation frame;
  frame.frame = true;
  const auto settle = [&] {
    ApplicationTestAccess::Render(application);
    ApplicationTestAccess::RenderInvalidation(application, frame, "test-settle");
    ApplicationTestAccess::RenderInvalidation(application, frame, "test-settle");
  };
  settle();

  const std::size_t verified = verifier.verified_frame_count();
  ApplicationTestAccess::RenderInvalidation(application, frame, "test-settled");
  Expect(verifier.verified_frame_count() == verified + 1,
         "a prepared frame that derives no damage is still compared with a full render");
  Expect(verifier.stale_frame_count() == 0, "a settled scene is not reported: " + verifier.last_report());
  Expect(ApplicationTestAccess::SceneValid(application), "and its scene stays");

  const SDL_FRect stale{200.0f, 120.0f, 10.0f, 6.0f};
  ApplicationTestAccess::CorruptScene(application, stale);
  ApplicationTestAccess::RenderInvalidation(application, frame, "test-missed");
  Expect(verifier.stale_frame_count() == 1,
         "pixels no unit damaged are reported on the frame that left them stale, not on a later one");
  const std::string& report = verifier.last_report();
  Expect(report.find("reason=test-missed") != std::string::npos && report.find("clips=none") != std::string::npos &&
             report.find("bbox=200,120,10,6") != std::string::npos,
         "the report names the frame, that it had no clips, and the region: " + report);
  Expect(!ApplicationTestAccess::SceneValid(application), "a scene found stale is repainted in full next");

  ApplicationTestAccess::Render(application);
  ApplicationTestAccess::RenderInvalidation(application, frame, "test-healed");
  Expect(verifier.stale_frame_count() == 1, "the full frame healed it");

  verifier.Configure(false);
  ApplicationTestAccess::CorruptScene(application, stale);
  ApplicationTestAccess::RenderInvalidation(application, frame, "test-off");
  Expect(verifier.stale_frame_count() == 1 && ApplicationTestAccess::SceneValid(application),
         "with the verifier off a frame without damage costs nothing and checks nothing");

  ApplicationTestAccess::Shutdown(application);
}

void TestRedrawVerifierReportsDamageThatKeepsChangingNothing() {
  EnsureDummySdlVideoInitialized();
  const auto scene_with = [](Uint32 tile_color) {
    render::SurfacePtr scene(SDL_CreateSurface(64, 48, SDL_PIXELFORMAT_ARGB8888));
    Expect(scene != nullptr, "the test should create its scene surface");
    SDL_FillSurfaceRect(scene.get(), nullptr, 0xff101010u);
    const SDL_Rect tile{40, 8, 16, 16};
    SDL_FillSurfaceRect(scene.get(), &tile, tile_color);
    return scene;
  };
  const SDL_FRect unchanged{4.0f, 4.0f, 20.0f, 10.0f};
  const SDL_FRect changing{40.0f, 8.0f, 16.0f, 16.0f};
  const std::vector<SDL_FRect> damage{unchanged, changing};
  std::uint64_t frame_index = 0;
  const auto frame = [&](std::span<const SDL_FRect> rects) {
    return app::VerifiedFrameInfo{.clips = {}, .damage = rects, .reason = "test", .frame_index = ++frame_index, .scale = 1.0f};
  };
  app::RedrawVerifier verifier;
  verifier.ObserveScene(scene_with(0xff000000u), frame(damage));
  for (std::size_t n = 1; n < app::RedrawVerifier::kOverdamageFrames; ++n) {
    verifier.ObserveScene(scene_with(0xff000000u + static_cast<Uint32>(n)), frame(damage));
  }
  Expect(verifier.overdamage_count() == 0, "damage that changed nothing for fewer frames than the limit is quiet");
  verifier.ObserveScene(scene_with(0xff0000ffu), frame(damage));
  Expect(verifier.overdamage_count() == 1,
         "a rect damaged for the limit of frames in a row with no pixel changing in it is reported, and the rect "
         "whose pixels change every frame is not");
  Expect(verifier.last_overdamage_report() == "QA-OVERDAMAGE frame=61 reason=test frames=60 rect=4,4,20,10 scale=1",
         "the report names the frame, its reason and the rect: " + verifier.last_overdamage_report());
  verifier.ObserveScene(scene_with(0xff00ff00u), frame(damage));
  Expect(verifier.overdamage_count() == 1, "a run of unchanged damage is reported once");

  verifier.ForgetScene();
  for (std::size_t n = 0; n < app::RedrawVerifier::kOverdamageFrames; ++n) {
    verifier.ObserveScene(scene_with(0xff000000u + static_cast<Uint32>(n)), frame(damage));
  }
  Expect(verifier.overdamage_count() == 1, "the frame after an unverified paint has no scene to compare with");
  verifier.ObserveScene(scene_with(0xff0000ffu), frame(damage));
  Expect(verifier.overdamage_count() == 2, "and the run counts from there");

  verifier.ForgetScene();
  const std::vector<SDL_FRect> only_unchanged{unchanged};
  const std::vector<SDL_FRect> only_changing{changing};
  for (std::size_t n = 0; n < 3 * app::RedrawVerifier::kOverdamageFrames; ++n) {
    const bool skip = n % 4 == 3;
    verifier.ObserveScene(scene_with(0xff000000u + static_cast<Uint32>(n)), frame(skip ? only_changing : only_unchanged));
  }
  Expect(verifier.overdamage_count() == 2, "a frame that leaves the rect alone ends its run");

  verifier.ForgetScene();
  const auto drawing_differently_at = [&](std::span<const SDL_FRect> changed_draws) {
    app::VerifiedFrameInfo info = frame(only_unchanged);
    info.changed_draws = changed_draws;
    return info;
  };
  const std::vector<SDL_FRect> under_the_damage{SDL_FRect{10.0f, 6.0f, 4.0f, 4.0f}};
  for (std::size_t n = 0; n < 2 * app::RedrawVerifier::kOverdamageFrames; ++n) {
    verifier.ObserveScene(scene_with(0xff000000u), drawing_differently_at(under_the_damage));
  }
  Expect(verifier.overdamage_count() == 2,
         "damage over a draw that changed is owed even when what covers the draw leaves every pixel as it was "
         "(soak 77330a6fbc99 at 4ae5f2158: 120 files opened one a frame, their first row under the find widget)");
  for (std::size_t n = 0; n < app::RedrawVerifier::kOverdamageFrames; ++n) {
    verifier.ObserveScene(scene_with(0xff000000u), drawing_differently_at(only_changing));
  }
  Expect(verifier.overdamage_count() == 3, "and a draw that changed somewhere else excuses nothing");

  verifier.ForgetScene();
  const auto under_a_menu = [&](std::span<const SDL_FRect> occluders) {
    app::VerifiedFrameInfo info = frame(only_unchanged);
    info.occluders = occluders;
    return info;
  };
  const std::vector<SDL_FRect> menu_over_part_of_it{SDL_FRect{12.0f, 0.0f, 30.0f, 40.0f}};
  for (std::size_t n = 0; n < 2 * app::RedrawVerifier::kOverdamageFrames; ++n) {
    verifier.ObserveScene(scene_with(0xff000000u), under_a_menu(menu_over_part_of_it));
  }
  Expect(verifier.overdamage_count() == 3,
         "damage partly under an opaque floating surface cannot be judged by the pixels shown (soak c8b30d910530: "
         "240 files opened one a frame, the breadcrumb's changing tail and three tabs under an open menu)");
  const std::vector<SDL_FRect> menu_elsewhere{SDL_FRect{40.0f, 0.0f, 30.0f, 40.0f}};
  for (std::size_t n = 0; n < app::RedrawVerifier::kOverdamageFrames; ++n) {
    verifier.ObserveScene(scene_with(0xff000000u), under_a_menu(menu_elsewhere));
  }
  Expect(verifier.overdamage_count() == 4, "and a surface over somewhere else excuses nothing");

  verifier.ForgetScene();
  for (std::size_t n = 0; n < 2 * app::RedrawVerifier::kOverdamageFrames; ++n) {
    verifier.ObserveScene(scene_with(0xff101010u + static_cast<Uint32>(n % 2)), frame(only_unchanged));
  }
  Expect(verifier.overdamage_count() == 4,
         "a theme that draws its text in the colour of its ground shows no change of a text (soak 8770846b40ac: "
         "the counter of a running search under a theme of one grey)");
}

void TestPrepareTimeDamageIsPaintedInItsFrame() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  const std::filesystem::path project = temp_dir.path() / "project";
  WriteFile(project / "alpha.cpp", "int value = 1;\nint other = 2;\n");
  app::AppStartupOptions options = HeadlessStartupOptions();
  options.project_path = project;

  app::Application application(options);
  Expect(ApplicationTestAccess::Initialize(application), "headless Initialize() should succeed");
  workspace::WorkspaceShell& shell = ApplicationTestAccess::Shell(application);
  workspace::WorkspaceShell::TestAccess::OpenSingleEditorTab(shell, project / "alpha.cpp");
  app::RedrawVerifier& verifier = ApplicationTestAccess::Verifier(application);
  verifier.Configure(true);
  ApplicationTestAccess::Render(application);
  (void)shell.ConsumePendingRenderInvalidation();

  for (const SDL_Keycode key : {SDLK_DOWN, SDLK_RIGHT, SDLK_END}) {
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.key = key;
    const auto result = ApplicationTestAccess::HandleEvent(application, event);
    Expect(result.redraw.HasAnyRedraw() && !result.redraw.full,
           "a caret move should ask for a partial repaint (a frame, which prep damages)");
    ApplicationTestAccess::RenderInvalidation(application, result.redraw, "caret-move");
  }
  Expect(verifier.verified_frame_count() == 3, "every caret move should be a verified partial frame");
  Expect(verifier.stale_frame_count() == 0,
         "a caret move should repaint the status bar in its own frame: " + verifier.last_report());

  ApplicationTestAccess::Shutdown(application);
}

void TestStaleFrameReportFormat() {
  render::PixelDiffResult diff;
  diff.count = 7;
  diff.min_x = 3;
  diff.min_y = 4;
  diff.box_width = 5;
  diff.box_height = 2;
  diff.first_x = 6;
  diff.first_y = 4;
  const SDL_Rect clips[] = {SDL_Rect{0, 0, 10, 10}, SDL_Rect{20, 30, 4, 5}};
  Expect(app::FormatStaleFrameReport(diff, app::VerifiedFrameInfo{.clips = clips,
                                                                  .reason = "caret",
                                                                  .frame_index = 42}) ==
             "QA-STALE frame=42 reason=caret pixels=7 bbox=3,4,5,2 first=6,4 "
             "clips=0,0,10,10;20,30,4,5 scale=1",
         "the QA-STALE line is a parsed format; its fields must not drift");
  Expect(app::FormatStaleFrameReport(diff, app::VerifiedFrameInfo{}).ends_with("clips=none scale=1"),
         "a report with no clips should say so");
  Expect(app::FormatStaleFrameReport(diff, app::VerifiedFrameInfo{.scale = 1.25f}).ends_with(" scale=1.25"),
         "the report names the pixel density its bbox and first pixel are in");
}

void TestHeadlessReinitializeAfterShutdown() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  app::Application application(HeadlessStartupOptions());
  for (int cycle = 0; cycle < 2; ++cycle) {
    Expect(ApplicationTestAccess::Initialize(application),
           "each Initialize() cycle should rebuild the window and renderer");
    Expect(ApplicationTestAccess::Window(application) != nullptr,
           "re-initialization should recreate the SDL window");
    ApplicationTestAccess::Render(application);
    ApplicationTestAccess::Shutdown(application);
    Expect(ApplicationTestAccess::Window(application) == nullptr,
           "each Shutdown() cycle should null the SDL window");
  }
}

void TestHeadlessDestructorShutsDownInitializedApp() {
  EnsureDummySdlVideoInitialized();
  TemporaryDirectory temp_dir;
  HeadlessHomeGuard homes(temp_dir.path());

  {
    app::Application application(HeadlessStartupOptions());
    Expect(ApplicationTestAccess::Initialize(application),
           "Initialize() should succeed before destructor-driven teardown");
    Expect(ApplicationTestAccess::Window(application) != nullptr,
           "the window should exist before the destructor runs");
  }
}

}


void TestLostWakeRelayNudgesAWaitStillBlockedAfterAPush() {
  std::atomic<int> nudged{0};
  app::LostWakeRelay relay(std::chrono::milliseconds(5), [&] { nudged.fetch_add(1); });
  relay.EnterBlockingWait();
  relay.NotePush();
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (nudged.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  relay.LeaveBlockingWait();
  Expect(nudged.load() == 1, "a push into a wait that stays blocked should be re-delivered once");
}

void TestLostWakeRelayStaysQuietWhenTheWakeArrives() {
  std::atomic<int> nudged{0};
  app::LostWakeRelay relay(std::chrono::milliseconds(20), [&] { nudged.fetch_add(1); });
  relay.NotePush();
  relay.EnterBlockingWait();
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  relay.LeaveBlockingWait();
  relay.EnterBlockingWait();
  relay.NotePush();
  relay.LeaveBlockingWait();
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  relay.EnterBlockingWait();
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  relay.LeaveBlockingWait();
  Expect(nudged.load() == 0 && relay.nudges() == 0,
         "a delivered wake, an early push and an idle wait should send no nudge");
}

void RegisterApplicationTests(std::vector<TestCase>& tests) {
  AddTest(tests, "Application/LostWakeRelayNudgesAWaitStillBlockedAfterAPush",
          TestLostWakeRelayNudgesAWaitStillBlockedAfterAPush);
  AddTest(tests, "Application/LostWakeRelayStaysQuietWhenTheWakeArrives",
          TestLostWakeRelayStaysQuietWhenTheWakeArrives);
  AddTest(tests, "Application/RedrawVerifierReportsOnlyStaleFrames",
          TestRedrawVerifierReportsOnlyStaleFrames);
  AddTest(tests, "Application/RedrawVerifierChecksAFrameThatDerivedNoDamage",
          TestRedrawVerifierChecksAFrameThatDerivedNoDamage);
  AddTest(tests, "Application/RedrawVerifierReportsDamageThatKeepsChangingNothing",
          TestRedrawVerifierReportsDamageThatKeepsChangingNothing);
  AddTest(tests, "Application/AQuitThatBecomesDueOnAScheduledWakeEndsTheLoop",
          TestAQuitThatBecomesDueOnAScheduledWakeEndsTheLoop);
  AddTest(tests, "Application/StaleFrameReportFormat", TestStaleFrameReportFormat);
  AddTest(tests, "Application/PrepareTimeDamageIsPaintedInItsFrame",
          TestPrepareTimeDamageIsPaintedInItsFrame);
  AddTest(tests, "Application/PresentationCacheReusedWhenUiScaleMatches",
          TestPresentationCacheReusedWhenUiScaleMatches);
  AddTest(tests, "Application/PresentationCacheInvalidatedWhenUiScaleChanges",
          TestPresentationCacheInvalidatedWhenUiScaleChanges);
AddTest(tests, "Application/ALateWakeIsDescribed", TestALateWakeIsDescribed);
    AddTest(tests, "Application/ChooseIdleWaitMapsHints", TestChooseIdleWaitMapsHints);
    AddTest(tests, "Application/ATimedWaitAnEventEndsKeepsItsDeadline",
            TestATimedWaitAnEventEndsKeepsItsDeadline);
  AddTest(tests, "Application/EventDrainBudgetYieldsOnlyWithPendingRedraw",
          TestEventDrainBudgetYieldsOnlyWithPendingRedraw);
  AddTest(tests, "Application/RedrawTraceFrameLinesCarryTheMonotonicClock",
          TestRedrawTraceFrameLinesCarryTheMonotonicClock);
  AddTest(tests, "Application/RedrawTraceFrameLinesCarryTheFramesOwnCpuTime",
          TestRedrawTraceFrameLinesCarryTheFramesOwnCpuTime);
  AddTest(tests, "Application/RedrawTraceAccumulatorCountsAndFlushes",
          TestRedrawTraceAccumulatorCountsAndFlushes);
  AddTest(tests, "Application/RedrawTraceAccumulatorIgnoresFramesWhenDisabled",
          TestRedrawTraceAccumulatorIgnoresFramesWhenDisabled);
  AddTest(tests, "Application/InitializeEnablesFocusClickThrough",
          TestInitializeEnablesFocusClickThrough);
  AddTest(tests, "Application/InitializeKeepsTheSelfDrawnWindowOffLibdecor",
          TestInitializeKeepsTheSelfDrawnWindowOffLibdecor);
  AddTest(tests, "Application/HeadlessInitializeAndShutdownTearsDownCleanly",
          TestHeadlessInitializeAndShutdownTearsDownCleanly);
  AddTest(tests, "Application/HeadlessRendersRetainedSceneFrame",
          TestHeadlessRendersRetainedSceneFrame);
  AddTest(tests, "Application/SceneTextureSurvivesScaledLogicalPresentation",
          TestSceneTextureSurvivesScaledLogicalPresentation);
  AddTest(tests, "Application/TheTexturesOfALostDeviceAreDropped", TestTheTexturesOfALostDeviceAreDropped);
  AddTest(tests, "Application/ARenderDeviceEventIsLoggedAndRepaintsTheWindow",
          TestARenderDeviceEventIsLoggedAndRepaintsTheWindow);
  AddTest(tests, "Application/ExposeRePresentsRetainedSceneInsteadOfRerendering",
          TestExposeRePresentsRetainedSceneInsteadOfRerendering);
  AddTest(tests, "Application/HeadlessReinitializeAfterShutdown",
          TestHeadlessReinitializeAfterShutdown);
  AddTest(tests, "Application/TwoClicksOnAdjacentLinesAreNoDoubleClick",
          TestTwoClicksOnAdjacentLinesAreNoDoubleClick);
  AddTest(tests, "Application/HeadlessDestructorShutsDownInitializedApp",
          TestHeadlessDestructorShutsDownInitializedApp);
}

}
