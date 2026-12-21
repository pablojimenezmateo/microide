#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace microide::platform {

void IgnoreBrokenPipeSignal();

void AllowParentToTraceWhenAskedByQa();

std::string UseUtf8CharacterLocale();

std::filesystem::path ProcessWorkingDirectory(int pid);

std::string MachineIdFromText(std::string_view text);

std::string MachineId();

bool InterruptProcess(int pid);

bool KillProcessWithArgument(int pid, std::string_view argument);

}
