#pragma once

#include <cstddef>
#include <cstdint>

namespace microide::mobile::frame {

inline constexpr std::int32_t kChanged = 1;
inline constexpr std::int32_t kEveryRow = 2;

enum Header : std::size_t {
  kFlags,
  kDamagedRows,
  kRows,
  kColumns,
  kFirstRow,
  kLineCount,
  kScrollBack,
  kCursorShown,
  kCursorRow,
  kCursorColumn,
  kCursorShape,
  kCursorColor,
  kCursorGlyphColor,
  kCursorGlyphOffset,
  kCursorGlyphLength,
  kCursorGlyphFace,
  kBackground,
  kArmed,
  kLocked,
  kSelecting,
  kStateHeaderInts,
  kBell = kStateHeaderInts,
  kHeaderInts,
};

enum PaletteSlot : std::size_t {
  kPaletteForeground,
  kPaletteBackground,
  kPaletteSelection,
  kPaletteFindMatch,
  kPaletteFindCurrent,
  kPaletteCursor,
  kPaletteAnsi,
  kPaletteSlots = kPaletteAnsi + 16,
};

inline constexpr std::size_t kRowHeaderInts = 4;
inline constexpr std::size_t kFillInts = 3;
inline constexpr std::size_t kGlyphInts = 5;
inline constexpr std::size_t kDecorationInts = 6;
inline constexpr std::size_t kMaxUtf16PerCell = 5;

constexpr std::size_t OpsCapacity(std::size_t rows, std::size_t columns) {
  return kHeaderInts + rows * (kRowHeaderInts + columns * (kFillInts + kGlyphInts + kDecorationInts));
}

constexpr std::size_t TextCapacity(std::size_t rows, std::size_t columns) {
  return (rows * columns + 1) * kMaxUtf16PerCell;
}

}
