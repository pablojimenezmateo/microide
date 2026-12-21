#include "project/NotesMigration.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <vector>

namespace {

namespace notes = microide::project::notes;
namespace workspace = microide::workspace;

void Require(bool condition) {
  if (!condition) {
    std::abort();
  }
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  if (data == nullptr) {
    return 0;
  }
  std::vector<std::byte> bytes(size);
  for (std::size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<std::byte>(data[i]);
  }
  workspace::PersistedNotesLayoutState state;
  if (!workspace::DecodeNotesLayoutRecord(bytes, &state)) {
    return 0;
  }
  Require(state.moves.size() <= workspace::kMaxPersistedNotesLayoutMoves);
  for (const notes::LegacyFolderMove& move : state.moves) {
    Require(notes::IsSafeLegacyMove(move));
  }
  std::vector<std::byte> encoded;
  Require(workspace::EncodeNotesLayoutRecord(state, &encoded));
  workspace::PersistedNotesLayoutState again;
  Require(workspace::DecodeNotesLayoutRecord(encoded, &again) && again.moves == state.moves &&
          again.complete == state.complete);
  return 0;
}
