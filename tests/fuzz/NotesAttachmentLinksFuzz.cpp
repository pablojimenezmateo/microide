#include "project/NotesLibrary.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace notes = microide::project::notes;

bool IsFlatStoredName(std::string_view name) {
  return !name.empty() && name != "." && name != ".." && name.find('/') == std::string_view::npos &&
         name.find('\0') == std::string_view::npos;
}

void CheckScannedNames(const std::vector<std::string>& names) {
  if (!std::ranges::is_sorted(names) || std::ranges::adjacent_find(names) != names.end()) {
    __builtin_trap();
  }
  for (const std::string& name : names) {
    if (!IsFlatStoredName(name)) {
      __builtin_trap();
    }
  }
}

void CheckFormattedLinkReadsBack(std::string_view input) {
  const std::string stored = notes::AttachmentCandidate(input, 1);
  for (const notes::AttachmentOrigin origin : {notes::AttachmentOrigin::Dropped, notes::AttachmentOrigin::Pasted}) {
    const std::vector<std::string> names =
        notes::CollectAttachmentLinks("x " + notes::FormatAttachmentLink(stored, origin) + " y");
    if (names.size() != 1 || names.front() != stored) {
      __builtin_trap();
    }
  }
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (data == nullptr) {
    return 0;
  }
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  CheckScannedNames(notes::CollectAttachmentLinks(input));
  if (size <= 255) {
    CheckFormattedLinkReadsBack(input);
  }
  return 0;
}
