#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "workspace/actions/WorkspaceActionTypes.h"

namespace microide::workspace {

struct ViewKeyBinding {
  std::string_view label;
  std::string_view chord;
  std::string_view when;
  std::optional<ActionId> action = std::nullopt;
};

inline constexpr std::string_view kEverySidebarList = "Sidebar list focused";
inline constexpr std::string_view kNotesViewFocused = "Notes view focused";
inline constexpr std::string_view kNotesFilterFocused = "Notes filter focused";

inline constexpr std::array kViewKeyBindings{
    ViewKeyBinding{"Open Row Menu", "Shift+F10", kEverySidebarList},
    ViewKeyBinding{"Open Row Menu", "Menu", kEverySidebarList},
    ViewKeyBinding{"Jump to a Row by Its Name", "a-z", "Files, Changes or Search view focused"},
    ViewKeyBinding{"Open File or Toggle Folder", "Enter", "Files view focused"},
    ViewKeyBinding{"Expand Folder", "Right", "Files view focused"},
    ViewKeyBinding{"Collapse Folder", "Left", "Files view focused"},
    ViewKeyBinding{"Rename…", "F2", "Files view focused", ActionId::RenamePath},
    ViewKeyBinding{"Delete…", "Delete", "Files view focused", ActionId::DeletePath},
    ViewKeyBinding{"Cut", "Ctrl+X", "Files view focused", ActionId::TreeCut},
    ViewKeyBinding{"Copy", "Ctrl+C", "Files view focused", ActionId::TreeCopy},
    ViewKeyBinding{"Paste", "Ctrl+V", "Files view focused", ActionId::TreePaste},
    ViewKeyBinding{"Open the Change's Default View", "Enter", "Changes view focused"},
    ViewKeyBinding{"Open Match", "Enter", "Search view focused"},
    ViewKeyBinding{"Open Problem", "Enter", "Problems view focused"},
    ViewKeyBinding{"Refresh Problems", "R", "Problems view focused"},
    ViewKeyBinding{"Open Test", "Enter", "Tests view focused"},
    ViewKeyBinding{"Run Test", "R", "Tests view focused"},
    ViewKeyBinding{"Refresh Tests", "Shift+R", "Tests view focused"},
    ViewKeyBinding{"Open Note", "Enter", kNotesViewFocused},
    ViewKeyBinding{"Expand Section", "Right", kNotesViewFocused},
    ViewKeyBinding{"Collapse Section", "Left", kNotesViewFocused},
    ViewKeyBinding{"Rename Note or Folder…", "F2", kNotesViewFocused, ActionId::RenameNote},
    ViewKeyBinding{"Delete Note or Folder", "Delete", kNotesViewFocused, ActionId::DeleteNote},
    ViewKeyBinding{"Go to the Filter from the First Row", "Up", kNotesViewFocused},
    ViewKeyBinding{"Open the First Match", "Enter", kNotesFilterFocused},
    ViewKeyBinding{"Clear the Filter", "Escape", kNotesFilterFocused},
};

}
