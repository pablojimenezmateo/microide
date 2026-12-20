#include "project/remote/RemoteServerCommand.h"

namespace microide::project::remote {

namespace {

constexpr std::string_view kServerChain =
    "c=\"$HOME/.local/share/microide/server/microide-server\"; "
    "[ -x \"$c\" ] || c=$(command -v microide-server) || exit 127; exec \"$c\"";

}

std::string ShellScriptCommand(std::string_view script, std::string_view argument) {
  std::string command = "sh -c '";
  command.append(script);
  command.append("'");
  if (!argument.empty()) {
    command.append(" ");
    command.append(argument);
  }
  return command;
}

std::string ServerChainCommand(std::string_view arguments, std::string_view socket_dir) {
  std::string script(kServerChain);
  script.append(" ");
  script.append(arguments);
  if (socket_dir.empty()) {
    return ShellScriptCommand(script);
  }
  script.append(" --socket-dir \"$0\"");
  return ShellScriptCommand(script, socket_dir);
}

std::string LastLine(std::string_view text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.remove_suffix(1);
  }
  const std::size_t newline = text.rfind('\n');
  return std::string(newline == std::string_view::npos ? text : text.substr(newline + 1));
}

}
