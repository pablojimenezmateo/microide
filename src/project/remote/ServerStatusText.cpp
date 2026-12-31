#include "project/remote/ServerStatusText.h"

#include <algorithm>
#include <ctime>
#include <cstdio>

namespace microide::project::remote {
namespace {

void Pad(std::string& line, std::size_t column) {
  if (const std::size_t width = DisplayColumns(line); width < column) {
    line.append(column - width, ' ');
  } else {
    line.push_back(' ');
  }
}

}

std::size_t DisplayColumns(std::string_view text) {
  return static_cast<std::size_t>(
      std::count_if(text.begin(), text.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

std::string PadLeft(std::string text, std::size_t columns) {
  const std::size_t width = DisplayColumns(text);
  if (width < columns) {
    text.insert(0, columns - width, ' ');
  }
  return text;
}

std::string PadRight(std::string text, std::size_t columns) {
  const std::size_t width = DisplayColumns(text);
  if (width < columns) {
    text.append(columns - width, ' ');
  }
  return text;
}

std::string FormatCount(std::size_t n, std::string_view one, std::string_view many) {
  return std::to_string(n) + " " + std::string(n == 1 ? one : many);
}

std::string FormatCpuShare(std::optional<std::int32_t> permille) {
  if (!permille.has_value()) {
    return std::string(kNotReported);
  }
  char text[32];
  std::snprintf(text, sizeof(text), *permille < 1000 ? "%.1f%%" : "%.0f%%", static_cast<double>(*permille) / 10.0);
  return text;
}

std::string FormatBytes(std::optional<std::int64_t> bytes) {
  if (!bytes.has_value()) {
    return std::string(kNotReported);
  }
  constexpr double kKilo = 1024.0;
  const double value = static_cast<double>(*bytes);
  char text[32];
  if (value >= kKilo * kKilo * kKilo) {
    std::snprintf(text, sizeof(text), "%.1f GB", value / (kKilo * kKilo * kKilo));
  } else if (value >= kKilo * kKilo) {
    std::snprintf(text, sizeof(text), "%.0f MB", value / (kKilo * kKilo));
  } else {
    std::snprintf(text, sizeof(text), "%.0f KB", value / kKilo);
  }
  return text;
}

std::string FormatBytesOf(std::int64_t used, std::int64_t total) {
  constexpr double kKilo = 1024.0;
  struct Unit {
    double bytes;
    const char* name;
  };
  constexpr Unit kUnits[] = {{kKilo * kKilo * kKilo * kKilo, "TB"}, {kKilo * kKilo * kKilo, "GB"}, {kKilo * kKilo, "MB"}};
  const Unit* unit = &kUnits[2];
  for (const Unit& candidate : kUnits) {
    if (static_cast<double>(total) >= candidate.bytes) {
      unit = &candidate;
      break;
    }
  }
  const double whole = static_cast<double>(total) / unit->bytes;
  char text[64];
  std::snprintf(text, sizeof(text), whole < 100.0 ? "%.1f / %.1f %s" : "%.0f / %.0f %s",
                static_cast<double>(used) / unit->bytes, whole, unit->name);
  return text;
}

std::string FormatLocalTime(std::uint64_t seconds_since_epoch) {
  const std::time_t time = static_cast<std::time_t>(seconds_since_epoch);
  std::tm local {};
  char text[32];
  if (::localtime_r(&time, &local) == nullptr ||
      std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local) == 0) {
    return std::string(kNotReported);
  }
  return text;
}

bool DiskIsLow(const ServerWorkspace& workspace) {
  if (!workspace.disk_free.has_value()) {
    return false;
  }
  constexpr std::int64_t kLowBytes = std::int64_t{10} << 30;
  const std::int64_t tenth = workspace.disk_total.value_or(0) / 10;
  return *workspace.disk_free < (tenth > 0 ? std::min(kLowBytes, tenth) : kLowBytes);
}

std::string FormatWorkspaceFigures(const ServerWorkspace& workspace) {
  std::string out = FormatCount(workspace.clients, "client", "clients");
  if (workspace.files.has_value()) {
    out += std::string(kFieldSeparator) + FormatCount(*workspace.files, "file", "files");
  }
  if (!workspace.watch.empty() && workspace.watch != "none") {
    out += std::string(kFieldSeparator) + "watch " + workspace.watch;
  }
  if (workspace.disk_free.has_value()) {
    out += std::string(kFieldSeparator) + (DiskIsLow(workspace) ? "low disk: " : "") +
           FormatBytes(workspace.disk_free) + " free";
  }
  return out;
}

std::string FormatAge(std::chrono::milliseconds age) {
  const std::int64_t seconds = std::max<std::int64_t>(age.count() / 1000, 0);
  if (seconds < 60) {
    return std::to_string(seconds) + " s";
  }
  const std::int64_t minutes = seconds / 60;
  if (minutes < 60) {
    return std::to_string(minutes) + " min";
  }
  const std::int64_t hours = minutes / 60;
  if (hours < 24) {
    return std::to_string(hours) + " h" + (minutes % 60 != 0 ? " " + std::to_string(minutes % 60) + " min" : "");
  }
  return std::to_string(hours / 24) + " d" + (hours % 24 != 0 ? " " + std::to_string(hours % 24) + " h" : "");
}

std::string ProcessDisplayName(const std::vector<std::string>& argv, std::size_t max_bytes) {
  std::string name;
  for (std::size_t i = 0; i < argv.size(); ++i) {
    std::string_view arg = argv[i];
    if (i == 0) {
      if (const std::size_t slash = arg.rfind('/'); slash != std::string_view::npos && slash + 1 < arg.size()) {
        arg.remove_prefix(slash + 1);
      }
    } else {
      name.push_back(' ');
    }
    name.append(arg);
    if (name.size() > max_bytes) {
      break;
    }
  }
  if (name.size() > max_bytes) {
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) {
      --cut;
    }
    name.resize(cut);
    name.append(kNotReported);
  }
  return name.empty() ? std::string("(no argv)") : name;
}

std::string TerminalPlace(std::string_view cwd, std::string_view root) {
  if (cwd.empty()) {
    return {};
  }
  if (!root.empty() && cwd == root) {
    return ".";
  }
  if (!root.empty() && cwd.size() > root.size() && cwd.starts_with(root) &&
      (root.back() == '/' || cwd[root.size()] == '/')) {
    return std::string(cwd.substr(root.size() + (root.back() == '/' ? 0 : 1)));
  }
  return std::string(cwd);
}

std::string FormatFigures(const ActivityFigures& figures) {
  return FormatCpuShare(figures.cpu_permille) + std::string(kFieldSeparator) + FormatBytes(figures.rss_bytes);
}

std::string FormatFigureColumns(const ActivityFigures& figures) {
  if (!figures.cpu_permille.has_value() && !figures.rss_bytes.has_value()) {
    return {};
  }
  constexpr std::size_t kCpuColumns = 5;
  constexpr std::size_t kMemoryColumns = 7;
  return PadLeft(FormatCpuShare(figures.cpu_permille), kCpuColumns) + " " +
         PadLeft(FormatBytes(figures.rss_bytes), kMemoryColumns);
}

std::string FormatHostCpu(const ServerHost& host) {
  std::string out;
  if (host.cpu_permille.has_value()) {
    out = std::to_string((*host.cpu_permille + 5) / 10) + "%";
  }
  if (host.cpus.has_value()) {
    out += (out.empty() ? std::string() : std::string(kFieldSeparator)) +
           FormatCount(static_cast<std::size_t>(*host.cpus), "core", "cores");
  }
  return out;
}

std::string FormatHostFigures(const ServerHost& host) {
  std::string out = FormatHostCpu(host);
  if (!out.empty()) {
    out.insert(0, "CPU ");
  }
  if (host.memory_total.has_value() && host.memory_available.has_value()) {
    out += (out.empty() ? std::string() : std::string(kFieldSeparator)) + "memory " +
           FormatBytesOf(*host.memory_total - *host.memory_available, *host.memory_total);
  }
  return out;
}

Pressure CpuPressure(const ServerHost& host) {
  constexpr std::int32_t kHighPermille = 600;
  constexpr std::int32_t kCriticalPermille = 900;
  const std::int32_t share = host.cpu_permille.value_or(0);
  return share >= kCriticalPermille ? Pressure::Critical : share >= kHighPermille ? Pressure::High : Pressure::Normal;
}

Pressure MemoryPressure(const ServerHost& host) {
  if (!host.memory_total.has_value() || !host.memory_available.has_value()) {
    return Pressure::Normal;
  }
  return *host.memory_available < *host.memory_total / 10  ? Pressure::Critical
         : *host.memory_available < *host.memory_total / 4 ? Pressure::High
                                                           : Pressure::Normal;
}

Pressure DiskPressure(const ServerWorkspace& workspace) {
  if (DiskIsLow(workspace)) {
    return Pressure::Critical;
  }
  return workspace.disk_free.has_value() && *workspace.disk_free < workspace.disk_total.value_or(0) / 5
             ? Pressure::High
             : Pressure::Normal;
}

std::vector<ServerDisk> DistinctDisks(const ServerStatus& status) {
  std::vector<ServerDisk> disks;
  for (const ServerWorkspace& workspace : status.workspaces) {
    if (!workspace.disk_free.has_value() || !workspace.disk_total.has_value() || *workspace.disk_total <= 0 ||
        *workspace.disk_free > *workspace.disk_total) {
      continue;
    }
    if (std::none_of(disks.begin(), disks.end(),
                     [&](const ServerDisk& seen) { return seen.workspace->disk_mount == workspace.disk_mount; })) {
      disks.push_back(ServerDisk{.workspace = &workspace, .total = *workspace.disk_total, .free = *workspace.disk_free});
    }
  }
  return disks;
}

std::vector<std::string> StatusRoots(const ServerStatus& status) {
  std::vector<std::string> roots;
  const auto add = [&](const std::string& root) {
    if (std::find(roots.begin(), roots.end(), root) == roots.end()) {
      roots.push_back(root);
    }
  };
  for (const ServerWorkspace& workspace : status.workspaces) {
    add(workspace.root);
  }
  if (status.terminals.has_value()) {
    for (const ServerTerminal& terminal : status.terminals->rows) {
      add(terminal.root);
    }
  }
  if (status.processes.has_value()) {
    for (const ServerProcess& process : *status.processes) {
      add(process.root);
    }
  }
  return roots;
}

namespace {

std::string WithoutControlCharacters(std::string_view text) {
  std::string shown;
  shown.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    const auto byte = static_cast<unsigned char>(text[i]);
    const auto next = i + 1 < text.size() ? static_cast<unsigned char>(text[i + 1]) : 0;
    const bool two_byte_control = byte == 0xC2 && next >= 0x80 && next < 0xA0;
    const bool control = byte < 0x20 || byte == 0x7F || two_byte_control;
    shown.push_back(control ? '?' : text[i]);
    i += two_byte_control ? 1 : 0;
  }
  return shown;
}

}

std::string FormatServerStatusTable(const ServerStatus& status) {
  std::string out = "microide-server";
  if (!status.release.empty()) {
    out += " " + WithoutControlCharacters(status.release);
  }
  if (status.pid.has_value()) {
    out += std::string(kFieldSeparator) + "pid " + std::to_string(*status.pid);
  }
  if (status.uptime.has_value()) {
    out += std::string(kFieldSeparator) + "up " + FormatAge(*status.uptime);
  }
  out += std::string(kFieldSeparator) + FormatFigures(status.server);
  out += "\n";
  if (const std::string host = FormatHostFigures(status.host); !host.empty()) {
    out += "host" + std::string(kFieldSeparator) + host + "\n";
  }
  const std::vector<std::string> roots = StatusRoots(status);
  if (roots.empty()) {
    out += "  nothing open\n";
    return out;
  }
  constexpr std::size_t kNameColumn = 4;
  constexpr std::size_t kPidColumn = 44;
  constexpr std::size_t kStateColumn = 56;
  constexpr std::size_t kFiguresColumn = 76;
  for (const std::string& root : roots) {
    out += "\n" + (root.empty() ? std::string("(no workspace)") : WithoutControlCharacters(root));
    const auto workspace = std::find_if(status.workspaces.begin(), status.workspaces.end(),
                                        [&](const ServerWorkspace& w) { return w.root == root; });
    if (workspace != status.workspaces.end()) {
      out += std::string(kFieldSeparator) + FormatWorkspaceFigures(*workspace);
    } else {
      out += std::string(kFieldSeparator) + "not open";
    }
    out += "\n";
    const auto row = [&](const std::string& name, std::optional<int> pid, std::string state, const ActivityFigures& figures) {
      std::string line(kNameColumn, ' ');
      line += WithoutControlCharacters(name);
      Pad(line, kPidColumn);
      line += pid.has_value() ? "pid " + std::to_string(*pid) : std::string("-");
      Pad(line, kStateColumn);
      line += state;
      Pad(line, kFiguresColumn);
      line += FormatFigures(figures);
      out += line + "\n";
    };
    if (status.terminals.has_value()) {
      for (const ServerTerminal& terminal : status.terminals->rows) {
        if (terminal.root != root) {
          continue;
        }
        std::string place = TerminalPlace(terminal.cwd, terminal.root);
        if (!terminal.command.empty()) {
          place += (place.empty() ? "" : " ") + std::string("(") + terminal.command + ")";
        }
        row("terminal #" + std::to_string(terminal.handle) + (place.empty() ? "" : " " + place), terminal.pid,
            terminal.exited ? std::string("exited") : FormatCount(terminal.clients, "client", "clients"),
            terminal.figures);
      }
    }
    if (status.processes.has_value()) {
      for (const ServerProcess& process : *status.processes) {
        if (process.root != root) {
          continue;
        }
        std::string state = process.exited                  ? std::string("exited")
                            : process.detached_for.has_value() ? (process.kept ? "kept " : "detached ") +
                                                                     FormatAge(*process.detached_for)
                                                               : std::string("running");
        row(ProcessDisplayName(process.argv, kPidColumn - kNameColumn - 2), process.pid, std::move(state),
            process.figures);
      }
    }
  }
  return out;
}

}
