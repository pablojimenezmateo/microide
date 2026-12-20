#pragma once

#include <string>
#include <string_view>

namespace microide::project::remote {

std::string ShellScriptCommand(std::string_view script, std::string_view argument = {});

std::string ServerChainCommand(std::string_view arguments, std::string_view socket_dir = {});

std::string LastLine(std::string_view text);

}
