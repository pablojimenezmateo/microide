#include "workspace/actions/ActionHandler.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "util/Parse.h"
#include "workspace/actions/ActionTable.h"
#include "workspace/services/NotesSyncService.h"
#include "workspace/services/RemoteHostService.h"

namespace microide::workspace {

namespace {

using Id = ActionId;
using Outcome = ActionOutcome;

using Hosts = RemoteHostService;

template <Outcome (*handler)(const ActionCall&, Hosts&)>
Outcome WithHosts(const ActionCall& call) {
  Hosts* hosts = call.context.RemoteHosts();
  return hosts != nullptr ? handler(call, *hosts) : Outcome::Rejected("Remote hosts are not available here");
}

std::string NamedOrSoleHost(const ActionCall& call, const Hosts& hosts) {
  return call.args.empty() ? hosts.SoleHost() : call.args[0];
}

std::string NamedOrProjectHost(const ActionCall& call, const Hosts& hosts, std::size_t at) {
  std::string host = call.args.size() > at ? call.args[at] : hosts.HostOfProject(call.context.ProjectRoot());
  return host.empty() ? hosts.SoleHost() : host;
}

Outcome OnAHost(bool ran, const std::string& host, std::string_view usage) {
  return Outcome::HandledIf(ran, host.empty() ? "usage: " + std::string(usage) : "No remote host \"" + host + "\"");
}

std::optional<std::uint64_t> Handle(const std::string& text) {
  const std::optional<std::int64_t> handle = util::ParseInt64(text);
  return handle.has_value() && *handle > 0 ? std::optional(static_cast<std::uint64_t>(*handle)) : std::nullopt;
}

Outcome ShowView(const ActionCall& call, SidebarMode mode, std::string_view why) {
  const SidebarViewSpec* view = FindBuiltinSidebarView(mode);
  return Outcome::HandledIf(
      view != nullptr && call.context.ShowSidebarView(
                             SidebarViewInfo{.id = view->id, .label = view->label, .mode = view->mode}, {}, {}),
      why);
}

bool BringForward(const ActionCall& call, const std::filesystem::path& root) {
  return root == call.context.ProjectRoot() || call.context.OpenProject(root, true, true);
}

template <Outcome (*handler)(const ActionCall&, Hosts&, const std::filesystem::path& root)>
Outcome InRemoteProject(const ActionCall& call, Hosts& hosts) {
  const std::filesystem::path root =
      call.args.empty() ? call.context.ProjectRoot() : std::filesystem::path(call.args[0]);
  if (!hosts.IsRemoteProject(root)) {
    return Outcome::Rejected(call.args.empty() ? "The active project is not a remote project"
                                               : root.string() + " is not an open remote project");
  }
  if (!BringForward(call, root)) {
    return Outcome::Rejected("Cannot bring " + root.string() + " forward");
  }
  return handler(call, hosts, root);
}

Outcome OpenLocalTerminal(const ActionCall& call, Hosts& hosts) {
  if (!hosts.IsRemoteProject(call.context.ProjectRoot())) {
    return Outcome::Rejected("The active project is not a remote project: Terminal > New is local here");
  }
  return Outcome::HandledIf(hosts.OpenLocalTerminal(), "Cannot open a local terminal");
}

Outcome OpenFolder(const ActionCall& call, Hosts& hosts) {
  if (call.args.empty()) {
    call.context.OpenRemoteHostPrompt();
    return Outcome::Handled();
  }
  std::string error;
  const std::optional<std::filesystem::path> tree = hosts.PrepareRemoteFolder(call.args[0], &error);
  if (!tree.has_value()) {
    return Outcome::Rejected("Cannot open \"" + call.args[0] + "\": " + error);
  }
  return Outcome::HandledIf(call.context.OpenProject(*tree, true, true),
                            "Cannot open the mirror of \"" + call.args[0] + "\"");
}

Outcome ResolveConflict(const ActionCall& call, Hosts& hosts) {
  const std::string how = call.args.size() < 2 ? std::string() : call.args[1];
  bool known = false;
  if (how == "compare" || how == "merge") {
    const std::filesystem::path root = hosts.ProjectOfConflict(call.args[0]);
    if (!root.empty() && !BringForward(call, root)) {
      return Outcome::Rejected("Cannot bring " + root.string() + " forward");
    }
  }
  if (how == "compare") {
    known = hosts.CompareConflict(call.args[0]);
  } else if (how == "merge") {
    known = hosts.MergeConflict(call.args[0]);
  } else if (how == "local" || how == "remote") {
    known = hosts.ResolveConflict(call.args[0], how == "local");
  } else {
    return Outcome::Rejected("usage: remote-resolve <path> <local|remote|compare|merge>");
  }
  return Outcome::HandledIf(known, "\"" + call.args[0] + "\" is not a conflict in a remote project");
}

Outcome ResolveAllConflicts(const ActionCall& call, Hosts& hosts) {
  const std::string mode = call.args.empty() ? std::string() : call.args.back();
  if (call.args.size() > 2 || (mode != "local" && mode != "remote")) {
    return Outcome::Rejected("usage: remote-resolve-all [root] <local|remote>");
  }
  if (call.args.size() == 1 && !call.context.HasProjectRoot()) {
    return Outcome::Rejected("No active project");
  }
  const std::filesystem::path root =
      call.args.size() == 2 ? std::filesystem::path(call.args[0]) : call.context.ProjectRoot();
  return Outcome::HandledIf(hosts.ResolveAllConflicts(root, mode == "local"), "No conflicts in " + root.string());
}

Outcome SettleBlockedSave(const ActionCall& call, Hosts& hosts) {
  if (call.args.size() != 2 || (call.args[1] != "retry" && call.args[1] != "replace")) {
    return Outcome::Rejected("usage: remote-blocked <path|root> <retry|replace>");
  }
  const bool replace = call.args[1] == "replace";
  return Outcome::HandledIf(hosts.SettleBlockedSaves(call.args[0], replace) ||
                                call.context.notes_sync().SettleBlockedSaves(call.args[0], replace),
                            "No save refused by the host at \"" + call.args[0] + "\"");
}

Outcome ShowConflicts(const ActionCall& call, Hosts&, const std::filesystem::path&) {
  return ShowView(call, SidebarMode::Conflicts, "Cannot show the Conflicts view");
}

Outcome ShowLog(const ActionCall& call, Hosts& hosts) {
  const std::string host = NamedOrSoleHost(call, hosts);
  return Outcome::HandledIf(!host.empty() && hosts.ShowLog(host),
                            host.empty() ? "usage: remote-show-log <host>" : "Not connected to \"" + host + "\"");
}

Outcome ShowStatus(const ActionCall& call, Hosts& hosts) {
  const std::string host = NamedOrProjectHost(call, hosts, 0);
  if (host.empty() || !hosts.ShowHost(host)) {
    return OnAHost(false, host, "remote-status <host>");
  }
  Outcome shown = ShowView(call, SidebarMode::Host, "Cannot show the Host view");
  if (shown.handled()) {
    call.context.SetCommandFeedback(hosts.StatusText());
  }
  return shown;
}

Outcome EndProcess(const ActionCall& call, Hosts& hosts) {
  const std::optional<std::uint64_t> handle = call.args.size() == 2 ? Handle(call.args[1]) : std::nullopt;
  if (!handle.has_value()) {
    return Outcome::Rejected("usage: remote-end-process <host> <handle>");
  }
  return Outcome::HandledIf(hosts.EndHostProcess(call.args[0], *handle),
                            "No remote host \"" + call.args[0] + "\"");
}

Outcome StopServer(const ActionCall& call, Hosts& hosts) {
  const bool restart = call.id == Id::RemoteRestartServer;
  const std::string host = NamedOrSoleHost(call, hosts);
  const std::optional<ServerStopRequest> request = host.empty() ? std::nullopt : hosts.ServerStop(host, restart);
  if (!request.has_value()) {
    return OnAHost(false, host, restart ? "remote-restart-server <host>" : "remote-stop-server <host>");
  }
  const std::optional<ServerEnds> ends = hosts.LiveServerEnds(host);
  if (ends.has_value() && ends->nothing()) {
    (void)hosts.StopServer(host, restart);
    return Outcome::Handled();
  }
  call.context.OpenServerStopPrompt(*request, ServerStopBody(*request, ends));
  if (!ends.has_value()) {
    hosts.AskServerStatus(host);
  }
  return Outcome::Handled();
}

Outcome TakeHostTerminals(const ActionCall& call, Hosts& hosts) {
  const bool attach = call.id == Id::RemoteAttachHostTerminals;
  std::vector<std::uint64_t> handles;
  for (std::size_t i = 1; i < call.args.size(); ++i) {
    const std::optional<std::uint64_t> handle = Handle(call.args[i]);
    if (!handle.has_value()) {
      return Outcome::Rejected("Not a terminal handle: \"" + call.args[i] + "\"");
    }
    handles.push_back(*handle);
  }
  if (handles.empty()) {
    return Outcome::Rejected(attach ? "usage: remote-attach-terminals <host> <handle>..."
                                    : "usage: remote-close-terminals <host> <handle>...");
  }
  if (!attach) {
    return Outcome::HandledIf(hosts.CloseHostTerminals(call.args[0], handles),
                              "No remote host \"" + call.args[0] + "\"");
  }
  return Try([&](std::string* error) {
    return hosts.AttachHostTerminals(call.context.ProjectRoot(), call.args[0], handles, error);
  });
}

Outcome Disconnect(const ActionCall& call, Hosts& hosts) {
  hosts.Disconnect(call.args.empty() ? std::string_view() : std::string_view(call.args[0]));
  return Outcome::Handled();
}

Outcome Reconnect(const ActionCall& call, Hosts& hosts) {
  const std::string host = NamedOrSoleHost(call, hosts);
  return OnAHost(!host.empty() && hosts.Reconnect(host), host, "remote-reconnect <host>");
}

Outcome SignIn(const ActionCall& call, Hosts& hosts) {
  const std::string_view host = call.args.empty() ? std::string_view() : std::string_view(call.args[0]);
  if (!hosts.AwaitsSignIn(host)) {
    return Outcome::Rejected("No host is waiting for a sign-in");
  }
  return Outcome::HandledIf(hosts.ShowSignInTerminal(host), "");
}

Outcome CopyCommand(const ActionCall& call, Hosts& hosts) {
  if (call.args.size() < 2) {
    return Outcome::Rejected("usage: remote-copy-command <host> <ssh|install|linger>");
  }
  const std::optional<std::string> text = hosts.CommandText(call.args[0], call.args[1]);
  if (!text.has_value() || !call.context.WriteClipboardText(*text)) {
    return Outcome::Rejected("No remote host \"" + call.args[0] + "\"");
  }
  call.context.Notify(NotificationService::Tone::Info, "Copied: " + *text);
  return Outcome::Handled();
}

Outcome ChangePortForward(const ActionCall& call, Hosts& hosts) {
  const bool forward = call.id == Id::RemoteForwardPort;
  const std::string command = forward ? "remote-forward-port " : "remote-unforward-port ";
  const std::optional<int> port = call.args.empty() ? std::nullopt : util::ParseInt(call.args[0]);
  if (!port.has_value() || *port < 1 || *port > 65535) {
    return Outcome::Rejected("usage: " + command + "<port> [host]");
  }
  const std::string number = std::to_string(*port);
  const std::string host = NamedOrProjectHost(call, hosts, 1);
  if (host.empty()) {
    const std::string title = (forward ? "Forward Port " : "Stop Forwarding Port ") + number + " on";
    return Outcome::HandledIf(call.context.OpenHostPick(title, command + number),
                              "Name the host: " + command + "<port> <host>");
  }
  const auto host_port = static_cast<std::uint16_t>(*port);
  return Outcome::HandledIf(forward ? hosts.ForwardPort(host, host_port) : hosts.CancelForward(host, host_port),
                            "No remote host \"" + host + "\"");
}

Outcome RemoveMirror(const ActionCall& call, Hosts& hosts) {
  if (call.args.empty()) {
    return Outcome::Rejected("usage: remote-remove-mirror <root> [discard]");
  }
  const bool discard = call.args.size() > 1 && call.args[1] == "discard";
  return Try([&](std::string* error) { return hosts.RemoveMirror(call.args[0], discard, error); });
}

Outcome ApplyHeldDeletes(const ActionCall& call, Hosts& hosts) {
  if (call.args.empty() && !call.context.HasProjectRoot()) {
    return Outcome::Rejected("No active project");
  }
  const std::filesystem::path root =
      call.args.empty() ? call.context.ProjectRoot() : std::filesystem::path(call.args[0]);
  return Outcome::HandledIf(hosts.ApplyHeldDeletes(root), "No held deletes in " + root.string());
}

Outcome OpenOfferedSession(const ActionCall&, Hosts& hosts, const std::filesystem::path& root) {
  return Outcome::HandledIf(hosts.OpenOfferedSession(root), "No other machine has left files open for this project");
}

Outcome ShowFileHistory(const ActionCall& call, Hosts& hosts) {
  const std::filesystem::path root = call.context.ProjectRoot();
  const std::filesystem::path path = call.context.ActiveTabPath();
  if (!hosts.IsRemoteProject(root) || path.empty()) {
    return Outcome::Rejected("File History is for a file of a remote project");
  }
  const std::string name = path.filename().string();
  if (!call.args.empty()) {
    return Outcome::HandledIf(hosts.OpenFileVersion(root, path, call.args[0]), "No such earlier version of " + name);
  }
  return Outcome::HandledIf(call.context.OpenFileHistoryPick(hosts.FileVersions(root, path), name),
                            "No earlier version of " + name +
                                " is kept here: the host has not replaced it since this mirror was made");
}

Outcome ShowHostChanges(const ActionCall& call, Hosts&, const std::filesystem::path&) {
  return ShowView(call, SidebarMode::HostChanges, "Cannot show Changed on Host");
}

Outcome ClearHostChanges(const ActionCall&, Hosts& hosts, const std::filesystem::path& root) {
  hosts.ClearHostChanges(root);
  return Outcome::Handled();
}

constexpr ActionTable<ActionHandler> kHandlers = []() consteval {
  ActionTable<ActionHandler> table;
  table.Assign(WithHosts<OpenLocalTerminal>, {Id::RemoteOpenLocalTerminal});
  table.Assign(WithHosts<OpenFolder>, {Id::RemoteOpenFolder});
  table.Assign(WithHosts<ResolveConflict>, {Id::RemoteResolveConflict});
  table.Assign(WithHosts<ResolveAllConflicts>, {Id::RemoteResolveAllConflicts});
  table.Assign(WithHosts<SettleBlockedSave>, {Id::RemoteBlockedSave});
  table.Assign(WithHosts<InRemoteProject<ShowConflicts>>, {Id::RemoteShowConflicts});
  table.Assign(WithHosts<ShowLog>, {Id::RemoteShowLog});
  table.Assign(WithHosts<ShowStatus>, {Id::RemoteShowStatus});
  table.Assign(WithHosts<EndProcess>, {Id::RemoteEndHostProcess});
  table.Assign(WithHosts<StopServer>, {Id::RemoteStopServer, Id::RemoteRestartServer});
  table.Assign(WithHosts<TakeHostTerminals>, {Id::RemoteAttachHostTerminals, Id::RemoteCloseHostTerminals});
  table.Assign(WithHosts<Disconnect>, {Id::RemoteDisconnect});
  table.Assign(WithHosts<Reconnect>, {Id::RemoteReconnect});
  table.Assign(WithHosts<SignIn>, {Id::RemoteSignIn});
  table.Assign(WithHosts<CopyCommand>, {Id::RemoteCopyCommand});
  table.Assign(WithHosts<ChangePortForward>, {Id::RemoteForwardPort, Id::RemoteUnforwardPort});
  table.Assign(WithHosts<RemoveMirror>, {Id::RemoteRemoveMirror});
  table.Assign(WithHosts<ApplyHeldDeletes>, {Id::RemoteApplyHeldDeletes});
  table.Assign(WithHosts<InRemoteProject<OpenOfferedSession>>, {Id::RemoteOpenOfferedSession});
  table.Assign(WithHosts<ShowFileHistory>, {Id::RemoteFileHistory});
  table.Assign(WithHosts<InRemoteProject<ShowHostChanges>>, {Id::RemoteShowHostChanges});
  table.Assign(WithHosts<InRemoteProject<ClearHostChanges>>, {Id::RemoteClearHostChanges});
  return table;
}();

}

ActionHandler RemoteActionHandler(ActionId id) { return kHandlers[id]; }

}
