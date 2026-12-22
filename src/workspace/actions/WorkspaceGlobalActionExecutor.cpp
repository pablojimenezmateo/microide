#include "workspace/actions/ActionHandler.h"

#include <filesystem>
#include <optional>
#include <string>
#include <utility>

#include "util/Log.h"
#include "util/Parse.h"
#include "util/StringUtil.h"
#include "workspace/WorkspaceCommandParsing.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/actions/WorkspaceActionRequests.h"
#include "workspace/registries/WorkspaceCommandRegistry.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

std::string CommandName(const ActionCall& call) {
  return std::string(FindWorkspaceActionSpec(call.id)->command_name);
}

Outcome SetTheme(const ActionCall& call) {
  const std::optional<ColorschemeRequest> request = BuildColorschemeRequest(call.args);
  if (!request.has_value()) {
    call.context.OpenColorThemePicker();
    return Outcome::Handled();
  }
  if (request->list) {
    call.context.ReportColorschemeNames();
    return Outcome::Handled();
  }
  return Outcome::HandledIf(call.context.ApplyColorscheme(request->name),
                            "Unknown theme: " + request->name + " (colorscheme list)");
}

template <ActionHandler handler>
Outcome WithAValue(const ActionCall& call) {
  if (call.args.empty() && call.source != ActionSource::Command) {
    call.context.OpenCommandPalette(CommandName(call) + " ");
    return Outcome::Handled();
  }
  return handler(call);
}

template <auto set>
Outcome SetSize(const ActionCall& call) {
  const std::optional<EditorPreferenceSizeRequest> request = BuildEditorPreferenceSizeRequest(call.args);
  if (!request.has_value()) {
    return Outcome::Rejected(CommandName(call) + " requires an integer from 1 to 16");
  }
  (void)(call.context.*set)(request->value);
  return Outcome::Handled();
}

float ScaleOf(const UiScaleRequest& request, float current) {
  switch (request.kind) {
    case UiScaleRequest::Kind::Step:
      return StepUiScale(current, request.delta);
    case UiScaleRequest::Kind::Reset:
      return 1.0f;
    case UiScaleRequest::Kind::Direct:
      return request.scale;
  }
  return current;
}

Outcome SetUiScale(const ActionCall& call) {
  const std::optional<UiScaleRequest> request = BuildUiScaleRequest(call.args);
  if (!request.has_value()) {
    return Outcome::Rejected("ui-scale requires a preset or numeric value");
  }
  call.context.ApplyUiScale(ScaleOf(*request, call.context.UiScale()));
  return Outcome::Handled();
}

template <auto parse, auto enabled, auto set>
Outcome SetOrToggle(const ActionCall& call) {
  if (call.args.empty()) {
    (call.context.*set)(!(call.context.*enabled)());
    return Outcome::Handled();
  }
  const auto request = parse(call.args);
  if (!request.has_value()) {
    return Outcome::Rejected(CommandName(call) + " expects on or off");
  }
  (call.context.*set)(request->enabled);
  return Outcome::Handled();
}

Outcome Focus(const ActionCall& call) {
  const FocusRequest request = BuildFocusRequest(call.args);
  return Outcome::HandledIf(call.context.Focus(request.target),
                            "Cannot focus target: " +
                                (request.raw_target.empty() ? std::string("<empty>") : request.raw_target));
}

Outcome CycleFocus(const ActionCall& call) {
  call.context.CycleSurfaceFocus(call.id == Id::FocusPreviousPart);
  return Outcome::Handled();
}

Outcome OpenPalette(const ActionCall& call) {
  call.context.OpenCommandPalette();
  return Outcome::Handled();
}

Outcome FocusNotifications(const ActionCall& call) {
  return Outcome::HandledIf(call.context.FocusNotifications(), "No notifications to focus");
}

Outcome CancelSaveWait(const ActionCall& call) {
  const std::optional<std::size_t> wait = call.args.empty() ? std::nullopt : util::ParseSize(call.args[0]);
  return Outcome::HandledIf(wait.has_value() && call.context.CancelSaveWait(*wait), "Nothing is waiting to save");
}

Outcome OpenUrl(const ActionCall& call) {
  if (call.args.empty()) {
    return Outcome::Rejected("usage: open-url <url>");
  }
  return Outcome::HandledIf(call.context.OpenExternalUrl(call.args[0]), "Cannot open \"" + call.args[0] + "\"");
}

Outcome BrowseFolder(const ActionCall& call) {
  return Outcome::HandledUnless(call.context.OpenFolderPick(
      call.args.empty() ? std::filesystem::path{} : std::filesystem::path(call.args.front())));
}

Outcome SetLineEnding(const ActionCall& call) {
  constexpr std::string_view kNoFile = "No editable file to change the line endings of";
  if (call.args.empty()) {
    return Outcome::HandledIf(call.context.OpenLineEndingPick(), kNoFile);
  }
  const std::string ending = util::ToLowerAscii(call.args.front());
  if (ending != "lf" && ending != "crlf") {
    return Outcome::Rejected("line-ending expects lf or crlf");
  }
  return Outcome::HandledIf(
      call.context.SetActiveLineEnding(ending == "lf" ? util::LineEnding::LF : util::LineEnding::CRLF), kNoFile);
}

Outcome PickIndentation(const ActionCall& call) {
  return Outcome::HandledIf(call.context.OpenIndentationPick(), "No editable file to change the indentation of");
}

Outcome ShowOutput(const ActionCall& call) {
  if (call.args.empty()) {
    return Outcome::Rejected("usage: show-output <channel-id>");
  }
  return Outcome::HandledIf(call.context.ShowOutputChannel(call.args[0]),
                            "No output channel \"" + call.args[0] + "\"");
}

Outcome RunNotificationAction(const ActionCall& call) {
  if (call.args.size() < 2) {
    return Outcome::Rejected("usage: notification-action <row-key|row-index> <action-label|action-index>");
  }
  std::string error;
  const std::optional<NotificationAction> action =
      call.context.TakeNotificationAction(call.args[0], call.args[1], &error);
  return action.has_value() ? call.Run(action->id, action->args) : Outcome::Rejected(std::move(error));
}

Outcome RunBannerAction(const ActionCall& call) {
  if (call.args.empty()) {
    return Outcome::Rejected("usage: banner-action <Compare|Reload|Overwrite|Keep|Retry|Save As>");
  }
  return Try([&](std::string* error) {
    return call.context.ActivateEditorBanner(JoinCommandArguments(call.args, 0), error);
  });
}

template <TabEntry::Kind kind>
Outcome OpenToolTab(const ActionCall& call) {
  call.context.OpenToolTab(kind);
  return Outcome::Handled();
}

Outcome ToggleMarkdownView(const ActionCall& call) {
  return Try([&](std::string* error) { return call.context.ToggleMarkdownView(error); });
}

Outcome ReloadPlugins(const ActionCall& call) {
  if (!call.context.PluginRuntimeEnabled()) {
    return Outcome::Rejected("Lua plugin runtime unavailable");
  }
  call.context.ReloadPluginsWithFeedback();
  return Outcome::Handled();
}

Outcome RunTests(const ActionCall& call) {
  return Try(
      [&](std::string* error) {
        return call.args.empty() ? call.context.RunAllDiscoveredTests(error) : call.context.RunTests(call.args, error);
      },
      "Test run failed");
}

Outcome DiscoverTests(const ActionCall& call) {
  return Try([&](std::string* error) { return call.context.DiscoverTestsForActiveBuffer(error); },
             "Test discovery failed");
}

Outcome Quit(const ActionCall& call) {
  util::Log("microide quit: the Quit action");
  call.context.RequestQuit();
  return Outcome::Handled();
}

Outcome SetSetting(const ActionCall& call) {
  if (call.args.empty()) {
    return Outcome::Rejected("set-setting requires <id> <value>");
  }
  return Outcome::HandledIf(call.context.SetSettingValue(call.args[0], JoinCommandArguments(call.args, 1)),
                            "set-setting: unknown setting or invalid value for \"" + call.args[0] + "\"");
}

consteval void AddPreferenceActions(ActionTable<ActionHandler>& table) {
  using Context = WorkspaceActionContext;
  table.Assign(SetTheme, {Id::Colorscheme});
  table.Assign(Do<&Context::ToggleColorTheme>, {Id::ToggleColorTheme});
  table.Assign(Do<&Context::ReloadThemes>, {Id::ThemeReload});
  table.Assign(WithAValue<SetSize<&Context::SetTabSize>>, {Id::TabSize});
  table.Assign(WithAValue<SetSize<&Context::SetIndentWidth>>, {Id::IndentWidth});
  table.Assign(WithAValue<SetUiScale>, {Id::UiScale});
  table.Assign(SetOrToggle<BuildSoftTabsRequest, &Context::SoftTabsEnabled, &Context::SetSoftTabs>, {Id::SoftTabs});
  table.Assign(SetOrToggle<BuildWrapRequest, &Context::SoftWrapEnabled, &Context::SetSoftWrap>, {Id::Wrap});
  table.Assign(SetLineEnding, {Id::LineEnding});
  table.Assign(PickIndentation, {Id::Indentation});
  table.Assign(SetSetting, {Id::SetSetting});
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  using Context = WorkspaceActionContext;
  ActionTable<ActionHandler> table;
  AddPreferenceActions(table);
  table.Assign(Do<&Context::ToggleWindowFullscreen>, {Id::ToggleFullscreen});
  table.Assign(Focus, {Id::Focus});
  table.Assign(CycleFocus, {Id::FocusNextPart, Id::FocusPreviousPart});
  table.Assign(OpenPalette, {Id::OpenCommandPalette});
  table.Assign(FocusNotifications, {Id::FocusNotifications});
  table.Assign(CancelSaveWait, {Id::CancelSaveWait});
  table.Assign(OpenUrl, {Id::OpenUrl});
  table.Assign(BrowseFolder, {Id::BrowseFolder});
  table.Assign(ShowOutput, {Id::ShowOutput});
  table.Assign(RunNotificationAction, {Id::NotificationAction});
  table.Assign(RunBannerAction, {Id::BannerAction});
  table.Assign(OpenToolTab<TabEntry::Kind::Settings>, {Id::OpenSettings});
  table.Assign(OpenToolTab<TabEntry::Kind::Shortcuts>, {Id::OpenKeyboardShortcuts});
  table.Assign(ToggleMarkdownView, {Id::ToggleMarkdownView});
  table.Assign(Do<&Context::OpenAbout>, {Id::OpenHelpAbout});
  table.Assign(Do<&Context::ToggleStatusBar>, {Id::ToggleStatusBar});
  table.Assign(Do<&Context::ToggleLayoutMode>, {Id::ToggleLayoutMode});
  table.Assign(ReloadPlugins, {Id::PluginsReload});
  table.Assign(RunTests, {Id::TestsRun});
  table.Assign(InProject<DiscoverTests>, {Id::TestsDiscover});
  table.Assign(Quit, {Id::Quit});
  return table;
}();

}

ActionHandler GlobalActionHandler(ActionId id) { return kHandlers[id]; }

}
