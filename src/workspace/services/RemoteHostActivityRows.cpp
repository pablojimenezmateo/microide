#include "workspace/services/RemoteHostActivityRows.h"

#include <algorithm>
#include <filesystem>

#include "project/remote/ServerStatusText.h"
#include "util/Parse.h"

namespace microide::workspace {
namespace {

namespace remote = project::remote;
using Item = plugin::PluginHost::SidebarItem;

struct Totals {
  remote::ActivityFigures sum;
  void Add(const remote::ActivityFigures& figures) {
    if (figures.rss_bytes.has_value()) {
      sum.rss_bytes = sum.rss_bytes.value_or(0) + *figures.rss_bytes;
    }
    if (figures.cpu_permille.has_value()) {
      sum.cpu_permille = static_cast<std::int32_t>(
          std::min<std::int64_t>(std::int64_t{sum.cpu_permille.value_or(0)} + *figures.cpu_permille, 1'000'000'000));
    }
  }
};

struct MeterRow {
  std::string id;
  std::string label;
  std::string value;
  std::optional<Item::Meter> meter;
};

Item::Meter MeterOf(std::int64_t used, std::int64_t total, remote::Pressure pressure) {
  using Level = Item::Meter::Level;
  return Item::Meter{
      .permille = static_cast<std::uint16_t>(std::clamp<std::int64_t>(used * 1000 / std::max<std::int64_t>(total, 1), 0, 1000)),
      .level = pressure == remote::Pressure::Critical ? Level::Critical
               : pressure == remote::Pressure::High   ? Level::High
                                                      : Level::Normal};
}

std::vector<MeterRow> HostMeters(const remote::ServerStatus& status) {
  std::vector<MeterRow> meters;
  const remote::ServerHost& host = status.host;
  if (std::string cpu = remote::FormatHostCpu(host); !cpu.empty()) {
    meters.push_back(MeterRow{.id = "cpu", .label = "CPU", .value = std::move(cpu)});
    if (host.cpu_permille.has_value()) {
      meters.back().meter = MeterOf(*host.cpu_permille, 1000, remote::CpuPressure(host));
    }
  }
  if (host.memory_total.has_value() && host.memory_available.has_value()) {
    const std::int64_t used = *host.memory_total - *host.memory_available;
    meters.push_back(MeterRow{.id = "memory",
                              .label = "Memory",
                              .value = remote::FormatBytesOf(used, *host.memory_total),
                              .meter = MeterOf(used, *host.memory_total, remote::MemoryPressure(host))});
  }
  const std::vector<remote::ServerDisk> disks = remote::DistinctDisks(status);
  for (const remote::ServerDisk& disk : disks) {
    const std::string& mount = disk.workspace->disk_mount;
    meters.push_back(MeterRow{.id = "disk:" + mount,
                              .label = disks.size() > 1 && !mount.empty() ? "Disk " + mount : std::string("Disk"),
                              .value = remote::FormatBytesOf(disk.total - disk.free, disk.total),
                              .meter = MeterOf(disk.total - disk.free, disk.total,
                                               remote::DiskPressure(*disk.workspace))});
  }
  return meters;
}

template <typename Row>
void AppendMeterRows(const remote::ServerStatus& status, Row&& row) {
  const std::vector<MeterRow> meters = HostMeters(status);
  std::size_t label_columns = 0;
  std::size_t value_columns = 0;
  for (const MeterRow& meter : meters) {
    label_columns = std::max(label_columns, remote::DisplayColumns(meter.label));
    value_columns = std::max(value_columns, remote::DisplayColumns(meter.value));
  }
  for (const MeterRow& meter : meters) {
    row(meter.id, 1, remote::PadRight(meter.label, label_columns), remote::PadLeft(meter.value, value_columns))
        .meter = meter.meter;
  }
}

std::string WithState(std::string label, std::string_view state) {
  if (!state.empty()) {
    label.append(remote::kFieldSeparator).append(state);
  }
  return label;
}

std::string WorkspaceLabel(const remote::ServerWorkspace& workspace) {
  const std::filesystem::path root(workspace.root);
  const std::string name = root.filename().string();
  if (name.empty()) {
    return workspace.root;
  }
  std::string label = name;
  if (workspace.clients != 1) {
    label = WithState(std::move(label),
                      workspace.clients == 0 ? std::string("no client")
                                             : remote::FormatCount(workspace.clients, "client", "clients"));
  }
  if (workspace.watch == "polling") {
    label = WithState(std::move(label), "polling");
  }
  return WithState(std::move(label), root.parent_path().string());
}

std::string TerminalLabel(const remote::ServerTerminal& terminal) {
  std::string place =
      terminal.command.empty() ? remote::TerminalPlace(terminal.cwd, terminal.root) : terminal.command;
  if (place.empty() || place == ".") {
    place = terminal.root.empty() ? std::string("~") : std::filesystem::path(terminal.root).filename().string();
  }
  return WithState("#" + std::to_string(terminal.handle) + " " + place,
                   terminal.exited         ? std::string("exited")
                   : terminal.clients == 0 ? std::string("no tab")
                   : terminal.clients > 1  ? remote::FormatCount(terminal.clients, "client", "clients")
                                           : std::string());
}

std::string ProcessLabel(const remote::ServerProcess& process) {
  return WithState(remote::ProcessDisplayName(process.argv),
                   process.exited ? std::string("exited")
                   : process.detached_for.has_value()
                       ? std::string(process.kept ? "kept " : "detached ") + remote::FormatAge(*process.detached_for)
                       : std::string());
}

std::optional<HostRowId> ParseLocalHostRowId(std::string_view id);

}

std::vector<Item> BuildDockHostRows(std::string_view host, std::string_view connection_state,
                                    const remote::ServerStatus* status) {
  std::vector<Item> rows;
  rows.push_back(Item{.label = std::string(host),
                      .detail = std::string(connection_state),
                      .id = std::string(kDockHostRowId),
                      .detail_trailing = true});
  if (status == nullptr) {
    return rows;
  }
  AppendMeterRows(*status, [&rows](std::string id, int depth, std::string label, std::string detail) -> Item& {
    return rows.emplace_back(Item{.label = std::move(label),
                                  .detail = std::move(detail),
                                  .id = "dock:" + std::move(id),
                                  .depth = depth,
                                  .detail_trailing = true});
  });
  std::string summary = "server";
  if (status->terminals.has_value()) {
    summary.append(remote::kFieldSeparator).append(remote::FormatCount(status->terminals->rows.size(), "terminal", "terminals"));
  }
  if (status->processes.has_value()) {
    summary.append(remote::kFieldSeparator)
        .append(remote::FormatCount(status->processes->size(), "process", "processes"));
  }
  rows.push_back(Item{.label = std::move(summary), .id = std::string(kDockSummaryRowId), .depth = 1});
  return rows;
}

std::vector<Item> BuildHostActivityRows(const HostActivityInput& input) {
  std::vector<Item> rows;
  const remote::ServerStatus* status = input.status;
  const std::string prefix = input.beside_other_hosts ? HostRowPrefix(input.host) : std::string();
  const int group_depth = input.beside_other_hosts ? 1 : 0;
  const auto group = [&](std::string id, int depth, std::string label, std::string detail) {
    const bool closed = input.collapsed != nullptr && input.collapsed->count(id) > 0;
    rows.push_back(Item{.label = std::move(label),
                        .detail = std::move(detail),
                        .id = std::move(id),
                        .depth = depth,
                        .collapsible = true,
                        .collapsed = closed,
                        .detail_trailing = true});
    return !closed;
  };
  const auto row = [&](std::string id, int depth, std::string label, std::string detail) -> Item& {
    return rows.emplace_back(Item{.label = std::move(label),
                                  .detail = std::move(detail),
                                  .id = prefix + std::move(id),
                                  .depth = depth,
                                  .detail_trailing = true});
  };
  const auto listed = [](std::string label, std::size_t count) { return label + " " + std::to_string(count); };

  const bool host_open =
      group(input.beside_other_hosts ? HostGroupRowId(input.host) : std::string(kSoleHostGroupRowId), 0, input.host,
            input.connection_state);
  if (!host_open && input.beside_other_hosts) {
    return rows;
  }
  if (host_open) {
    if (status != nullptr) {
      AppendMeterRows(*status, row);
    }
    const std::string release = status != nullptr && !status->release.empty() ? status->release : input.server_release;
    std::string label = "Server" + (release.empty() ? std::string() : " " + release);
    if (!input.waiting_release.empty()) {
      label = WithState(std::move(label), "restart for " + input.waiting_release);
    } else if (status != nullptr && status->uptime.has_value()) {
      label = WithState(std::move(label), "up " + remote::FormatAge(*status->uptime));
    }
    row("server", 1, std::move(label),
        status != nullptr ? remote::FormatFigureColumns(status->server) : std::string());
  }
  if (status == nullptr) {
    return rows;
  }

  if (group(prefix + "group:workspaces", group_depth, listed("Workspaces", status->workspaces.size()), {})) {
    for (const remote::ServerWorkspace& workspace : status->workspaces) {
      Item& item = row("workspace:" + workspace.root, group_depth + 1, WorkspaceLabel(workspace),
                       workspace.files.has_value() ? remote::FormatCount(*workspace.files, "file", "files")
                                                   : std::string());
      item.dimmed = std::find(input.own_roots.begin(), input.own_roots.end(), workspace.root) == input.own_roots.end();
    }
  }

  if (!status->terminals.has_value()) {
    (void)group(prefix + "group:terminals", group_depth, "Terminals", "not reported");
  } else {
    Totals totals;
    for (const remote::ServerTerminal& terminal : status->terminals->rows) {
      totals.Add(terminal.figures);
    }
    if (group(prefix + "group:terminals", group_depth, listed("Terminals", status->terminals->rows.size()),
              remote::FormatFigureColumns(totals.sum))) {
      for (const remote::ServerTerminal& terminal : status->terminals->rows) {
        Item& item = row("terminal:" + std::to_string(terminal.handle), group_depth + 1, TerminalLabel(terminal),
                         terminal.exited ? std::string() : remote::FormatFigureColumns(terminal.figures));
        item.dimmed = terminal.exited;
      }
    }
  }

  if (!status->processes.has_value()) {
    (void)group(prefix + "group:processes", group_depth, "Processes", "not reported");
  } else {
    Totals totals;
    for (const remote::ServerProcess& process : *status->processes) {
      totals.Add(process.figures);
    }
    if (group(prefix + "group:processes", group_depth, listed("Processes", status->processes->size()),
              remote::FormatFigureColumns(totals.sum))) {
      for (const remote::ServerProcess& process : *status->processes) {
        Item& item = row("process:" + std::to_string(process.handle), group_depth + 1, ProcessLabel(process),
                         process.exited ? std::string() : remote::FormatFigureColumns(process.figures));
        item.dimmed = process.exited;
      }
    }
  }
  return rows;
}

std::string HostRowPrefix(std::string_view host) { return "@" + std::string(host) + " "; }

std::string HostGroupRowId(std::string_view host) { return "@" + std::string(host); }

std::optional<HostRowId> ParseHostRowId(std::string_view id) {
  std::string_view host;
  if (id.starts_with('@')) {
    const std::size_t space = id.find(' ');
    host = id.substr(1, space == std::string_view::npos ? std::string_view::npos : space - 1);
    if (host.empty()) {
      return std::nullopt;
    }
    if (space == std::string_view::npos) {
      return HostRowId{.kind = HostRowId::Kind::Host, .host = host};
    }
    id.remove_prefix(space + 1);
  }
  std::optional<HostRowId> parsed = ParseLocalHostRowId(id);
  if (parsed.has_value()) {
    parsed->host = host;
  }
  return parsed;
}

namespace {

std::optional<HostRowId> ParseLocalHostRowId(std::string_view id) {
  const std::size_t colon = id.find(':');
  const std::string_view kind = id.substr(0, colon);
  const std::string_view rest = colon == std::string_view::npos ? std::string_view() : id.substr(colon + 1);
  if (kind == "server" && colon == std::string_view::npos) {
    return HostRowId{.kind = HostRowId::Kind::Server};
  }
  if (kind == "group" && !rest.empty()) {
    return HostRowId{.kind = HostRowId::Kind::Group, .name = rest};
  }
  if (kind == "workspace" && !rest.empty()) {
    return HostRowId{.kind = HostRowId::Kind::Workspace, .name = rest};
  }
  if (kind == "terminal" || kind == "process") {
    const std::optional<std::int64_t> handle = util::ParseInt64(rest);
    if (!handle.has_value() || *handle <= 0) {
      return std::nullopt;
    }
    return HostRowId{.kind = kind == "terminal" ? HostRowId::Kind::Terminal : HostRowId::Kind::Process,
                     .handle = static_cast<std::uint64_t>(*handle)};
  }
  return std::nullopt;
}

}

}
