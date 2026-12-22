#pragma once

#include <array>
#include <cstddef>
#include <initializer_list>

#include "workspace/actions/WorkspaceActionTypes.h"

namespace microide::workspace {

template <typename Entry>
class ActionTable {
 public:
  consteval void Assign(Entry entry, std::initializer_list<ActionId> ids) {
    for (const ActionId id : ids) {
      Entry& slot = entries_.at(static_cast<std::size_t>(id));
      if (slot != Entry{}) {
        throw "an action is in the table twice";
      }
      slot = entry;
    }
  }

  consteval void RequireEveryAction() const {
    for (const Entry& entry : entries_) {
      if (entry == Entry{}) {
        throw "an action is missing from the table";
      }
    }
  }

  constexpr Entry operator[](ActionId id) const { return entries_[static_cast<std::size_t>(id)]; }

 private:
  std::array<Entry, kActionIdCount> entries_{};
};

}
