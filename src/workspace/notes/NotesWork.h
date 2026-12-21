#pragma once

#include <functional>
#include <memory>
#include <utility>

#include "project/FileWriteService.h"

namespace microide::workspace {

inline void BeginGuardedNotesWork(project::FileWriteService& writes, std::weak_ptr<int> alive,
                                  std::function<std::function<void()>()> job) {
  writes.Begin([job = std::move(job), alive = std::move(alive)]() -> project::FileWriteService::Continuation {
    std::function<void()> apply = job();
    return [alive, apply = std::move(apply)]() {
      if (alive.lock() != nullptr && apply) {
        apply();
      }
    };
  });
}

}
