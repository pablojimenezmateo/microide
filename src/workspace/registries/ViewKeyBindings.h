#pragma once

#include <array>
#include <string_view>

namespace microide::workspace {

struct ViewKeyBinding {
  std::string_view label;
  std::string_view chord;
  std::string_view when;
};

inline constexpr std::string_view kEverySidebarList = "Files, Changes, Search, Problems, Tests or Notes view focused";
inline constexpr std::string_view kNotesViewFocused = "Notes view focused";
inline constexpr std::string_view kNotesFilterFocused = "Notes filter focused";

inline constexpr std::array kViewKeyBindings{
    ViewKeyBinding{"Open Row Menu", "Shift+F10", kEverySidebarList},
    ViewKeyBinding{"Open Row Menu", "Menu", kEverySidebarList},
    ViewKeyBinding{"Jump to a Row by Its Name", "a-z", "Files, Changes or Search view focused"},
    ViewKeyBinding{"Open File or Toggle Folder", "Enter", "Files view focused"},
    ViewKeyBinding{"Expand Folder", "Right", "Files view focused"},
    ViewKeyBinding{"Collapse Folder", "Left", "Files view focused"},
    ViewKeyBinding{"Rename…", "F2", "Files view focused"},
    ViewKeyBinding{"Delete…", "Delete", "Files view focused"},
    ViewKeyBinding{"Cut", "Ctrl+X", "Files view focused"},
    ViewKeyBinding{"Copy", "Ctrl+C", "Files view focused"},
    ViewKeyBinding{"Paste", "Ctrl+V", "Files view focused"},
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
    ViewKeyBinding{"Rename Note…", "F2", kNotesViewFocused},
    ViewKeyBinding{"Delete Note", "Delete", kNotesViewFocused},
    ViewKeyBinding{"Go to the Filter from the First Row", "Up", kNotesViewFocused},
    ViewKeyBinding{"Open the First Match", "Enter", kNotesFilterFocused},
    ViewKeyBinding{"Clear the Filter", "Escape", kNotesFilterFocused},
};

}
