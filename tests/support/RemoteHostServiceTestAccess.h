#pragma once

#include <chrono>

#include "workspace/services/RemoteHostService.h"

namespace microide::workspace {

struct RemoteHostServiceTestAccess {
  static void SetQuitBudget(RemoteHostService& hosts, std::chrono::milliseconds budget) { hosts.quit_budget_ = budget; }
  static void WaitForSshWithoutEnd(RemoteHostService& hosts) {
    hosts.session_defaults_.master_probe_timeout = std::chrono::hours(1);
    hosts.session_defaults_.master_check_timeout = std::chrono::hours(1);
    hosts.session_defaults_.master_start_timeout = std::chrono::hours(1);
  }
  static void WaitForTheHostAtTeardown(RemoteHostService& hosts) {
    hosts.session_defaults_.teardown = {.flush = {.stall = std::chrono::minutes(10), .total = std::chrono::minutes(10)},
                                        .command_grace = std::chrono::minutes(10),
                                        .command_kill = std::chrono::minutes(10)};
    hosts.quit_budget_ = std::chrono::minutes(10);
  }
};

}
