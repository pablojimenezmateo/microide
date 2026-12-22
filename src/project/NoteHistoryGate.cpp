#include "project/NoteHistoryGate.h"

#include "project/NotesLibrary.h"

namespace microide::project {

FileWriteGate::Result NoteHistoryGate::WriteText(const std::filesystem::path& path, std::string_view text,
                                                 const WriteExpectation& expect, Signature signature) {
  if (expect.target() == util::WriteTarget::Replace && !expect.Check(path)) {
    const std::filesystem::path root = notes::NotesRoot();
    if (notes::IsNote(path, root)) {
      (void)notes::KeepVersionBeforeSave(root,
                                         path.lexically_normal().lexically_relative(root.lexically_normal()).generic_string(),
                                         text, std::chrono::system_clock::now(),
                                         interval_.load(std::memory_order_relaxed));
    }
  }
  return writes_.WriteText(path, text, expect, signature);
}

}
