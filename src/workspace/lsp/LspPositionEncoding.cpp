#include "workspace/lsp/LspPositionEncoding.h"

#include <algorithm>

#include "util/StringUtil.h"

namespace microide::workspace::lsp_encoding {

namespace {

std::size_t StepCodepoint(std::string_view line, std::size_t byte, char32_t& out_cp) {
  std::size_t len = util::Utf8SequenceLength(line, byte);
  if (len == 0 || byte + len > line.size()) {
    len = 1;
  }
  out_cp = util::DecodeUtf8Codepoint(line.substr(byte, len));
  return len;
}

std::size_t Utf16Units(char32_t cp) { return cp >= 0x10000 ? 2 : 1; }

}

PositionEncoding ParsePositionEncoding(std::string_view negotiated) {
  if (negotiated == "utf-8") {
    return PositionEncoding::Utf8;
  }
  if (negotiated == "utf-32") {
    return PositionEncoding::Utf32;
  }
  return PositionEncoding::Utf16;
}

std::size_t LspCharacterToByteColumn(std::string_view line, std::size_t character,
                                     PositionEncoding encoding, LspColumn* resume) {
  LspColumn reached;
  if (encoding == PositionEncoding::Utf8) {
    reached.byte = std::min(character, line.size());
    while (reached.byte > 0 && reached.byte < line.size() &&
           util::IsUtf8ContinuationByte(static_cast<unsigned char>(line[reached.byte]))) {
      --reached.byte;
    }
    reached.character = reached.byte;
  } else {
    if (resume != nullptr && resume->character <= character && resume->byte <= line.size()) {
      reached = *resume;
    }
    if (encoding == PositionEncoding::Utf32) {
      reached.byte +=
          util::Utf8ByteOffsetForCodepointCount(line.substr(reached.byte), character - reached.character);
      reached.character = character;
    } else {
      while (reached.byte < line.size() && reached.character < character) {
        char32_t cp = 0;
        const std::size_t len = StepCodepoint(line, reached.byte, cp);
        const std::size_t cp_units = Utf16Units(cp);
        if (reached.character + cp_units > character) {
          break;
        }
        reached.character += cp_units;
        reached.byte += len;
      }
    }
  }
  if (resume != nullptr) {
    *resume = reached;
  }
  return reached.byte;
}

std::size_t ByteColumnToLspCharacter(std::string_view line, std::size_t byte_column,
                                     PositionEncoding encoding) {
  const std::size_t clamped = std::min(byte_column, line.size());
  if (encoding == PositionEncoding::Utf8) {
    return clamped;
  }
  if (encoding == PositionEncoding::Utf32) {
    return util::Utf8CodepointCount(line.substr(0, clamped));
  }
  std::size_t byte = 0;
  std::size_t units = 0;
  while (byte < clamped) {
    char32_t cp = 0;
    const std::size_t len = StepCodepoint(line, byte, cp);
    if (byte + len > clamped) {
      break;
    }
    units += Utf16Units(cp);
    byte += len;
  }
  return units;
}

}
