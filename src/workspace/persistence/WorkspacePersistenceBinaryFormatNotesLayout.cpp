#include "workspace/persistence/WorkspacePersistenceBinaryInternal.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>


namespace microide::workspace {

namespace {

bool EncodeMove(const project::notes::LegacyFolderMove& move, std::vector<std::byte>* out) {
  out->clear();
  return AppendRecord(NotesLayoutMoveTag::From, [&](PrimitiveWriter& w) { return w.WriteString(move.from); }, out) &&
         AppendRecord(NotesLayoutMoveTag::To, [&](PrimitiveWriter& w) { return w.WriteString(move.to); }, out);
}

bool DecodeMove(std::span<const std::byte> input, project::notes::LegacyFolderMove* move) {
  *move = project::notes::LegacyFolderMove{};
  return ParseRecordStream<NotesLayoutMoveTag>(input, [&](NotesLayoutMoveTag tag, std::span<const std::byte> payload) {
    PrimitiveReader reader(payload);
    switch (tag) {
      case NotesLayoutMoveTag::From:
        return reader.ReadString(&move->from) && reader.remaining() == 0;
      case NotesLayoutMoveTag::To:
        return reader.ReadString(&move->to) && reader.remaining() == 0;
    }
    return true;
  });
}

}

bool EncodeNotesLayoutRecord(const PersistedNotesLayoutState& state, std::vector<std::byte>* out) {
  if (out == nullptr) {
    return false;
  }
  out->clear();
  if (!AppendRecord(NotesLayoutStateTag::Schema, [](PrimitiveWriter& w) { return w.WriteU32(kSchemaVersion); }, out)) {
    return false;
  }
  std::vector<std::byte> payload;
  for (const project::notes::LegacyFolderMove& move : state.moves) {
    if (!EncodeMove(move, &payload) ||
        !AppendTaggedRecord(static_cast<std::uint16_t>(NotesLayoutStateTag::Move), payload, out)) {
      return false;
    }
  }
  return AppendRecord(NotesLayoutStateTag::Complete, [&](PrimitiveWriter& w) { return w.WriteBool(state.complete); },
                      out);
}

bool DecodeNotesLayoutRecord(std::span<const std::byte> input, PersistedNotesLayoutState* state) {
  if (state == nullptr) {
    return false;
  }
  *state = PersistedNotesLayoutState{};
  bool seen_schema = false;
  return ParseRecordStream<NotesLayoutStateTag>(
             input,
             [&](NotesLayoutStateTag tag, std::span<const std::byte> payload) {
               PrimitiveReader reader(payload);
               switch (tag) {
                 case NotesLayoutStateTag::Schema: {
                   std::uint32_t schema = 0;
                   if (!reader.ReadU32(&schema) || reader.remaining() != 0 || schema != kSchemaVersion) {
                     return false;
                   }
                   seen_schema = true;
                   return true;
                 }
                 case NotesLayoutStateTag::Move: {
                   project::notes::LegacyFolderMove move;
                   if (!DecodeMove(payload, &move)) {
                     return false;
                   }
                   if (project::notes::IsSafeLegacyMove(move) &&
                       state->moves.size() < kMaxPersistedNotesLayoutMoves) {
                     state->moves.push_back(std::move(move));
                   }
                   return true;
                 }
                 case NotesLayoutStateTag::Complete:
                   return reader.ReadBool(&state->complete) && reader.remaining() == 0;
               }
               return true;
             }) &&
         seen_schema;
}

}
