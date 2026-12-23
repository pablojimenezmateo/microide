#include "compare/CompareSemanticMetadata.h"

#include <algorithm>
#include <cstddef>
#include <string>

#include "util/PerformanceCounters.h"
#include "util/StringUtil.h"

namespace microide::compare {

namespace {

bool IsControlByte(unsigned char byte) { return byte < 0x09 || (byte > 0x0d && byte < 0x20); }

TextByteCensus Minus(TextByteCensus whole, const TextByteCensus& part) {
  whole.bytes -= part.bytes;
  whole.control -= part.control;
  whole.nul -= part.nul;
  return whole;
}

TextByteCensus Plus(TextByteCensus whole, const TextByteCensus& part) {
  whole.bytes += part.bytes;
  whole.control += part.control;
  whole.nul += part.nul;
  return whole;
}

bool SubmodulePointerContent(std::string_view text, std::string* oid) {
  if (text.size() != 42 || text[0] != '-' || text.back() != '\n') {
    return false;
  }
  const std::string_view body = text.substr(1, 40);
  if (!std::all_of(body.begin(), body.end(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
      })) {
    return false;
  }
  if (oid != nullptr) {
    *oid = std::string(body);
  }
  return true;
}

bool LineEndingOnlyChange(std::string_view left, std::string_view right) {
  if (left == right) {
    return false;
  }
  std::size_t shared = util::CommonPrefixBytes(left, right);
  if (shared > 0 && left[shared - 1] == '\r') {
    --shared;
  }
  std::size_t left_index = shared;
  std::size_t right_index = shared;
  while (left_index < left.size() && right_index < right.size()) {
    char left_char = left[left_index];
    if (left_char == '\r') {
      left_char = '\n';
      left_index += (left_index + 1 < left.size() && left[left_index + 1] == '\n') ? 2 : 1;
    } else {
      ++left_index;
    }
    char right_char = right[right_index];
    if (right_char == '\r') {
      right_char = '\n';
      right_index += (right_index + 1 < right.size() && right[right_index + 1] == '\n') ? 2 : 1;
    } else {
      ++right_index;
    }
    if (left_char != right_char) {
      return false;
    }
  }
  return left_index == left.size() && right_index == right.size();
}

}

TextByteCensus CensusOfBytes(std::string_view text) {
  util::AddPerformanceCounter(util::PerfCounterId::CompareCensusBytes, text.size());
  TextByteCensus census{.bytes = text.size()};
  for (const unsigned char byte : text) {
    census.control += IsControlByte(byte) ? 1 : 0;
    census.nul += byte == 0 ? 1 : 0;
  }
  return census;
}

TextByteCensus CensusAfterEdit(const TextByteCensus& before, std::string_view old_text, std::string_view new_text) {
  const std::size_t prefix = util::CommonPrefixBytes(old_text, new_text);
  const std::size_t suffix = util::CommonSuffixBytes(old_text.substr(prefix), new_text.substr(prefix));
  const std::string_view removed = old_text.substr(prefix, old_text.size() - prefix - suffix);
  const std::string_view inserted = new_text.substr(prefix, new_text.size() - prefix - suffix);
  return Plus(Minus(before, CensusOfBytes(removed)), CensusOfBytes(inserted));
}

void CompareByteCensus::Follow(const CompareTextBuffer& left_text, const CompareTextBuffer& right_text) {
  if (left_source != left_text) {
    left = CensusOfBytes(*left_text);
    left_source = left_text;
  }
  if (right_source != right_text) {
    right = right_source != nullptr ? CensusAfterEdit(right, *right_source, *right_text) : CensusOfBytes(*right_text);
    right_source = right_text;
  }
}

CompareSemanticFileMetadata InferCompareSemanticFileMetadata(
    const CompareSemanticMetadataInput& input) {
  CompareSemanticFileMetadata metadata;
  metadata.new_path = input.path;
  metadata.old_path = input.old_path.value_or(input.path);
  metadata.old_executable = input.old_executable;
  metadata.new_executable = input.new_executable;

  if (input.git_entry.has_value()) {
    const auto& entry = *input.git_entry;
    if (entry.kind == project::GitRepositoryEntryKind::Renamed && entry.old_path.has_value()) {
      metadata.renamed = true;
      metadata.old_path = entry.old_path->relative_path;
      metadata.new_path = entry.path.relative_path;
    }
  } else if (input.old_path.has_value() && input.old_path != input.path) {
    metadata.renamed = true;
    metadata.old_path = *input.old_path;
  }

  metadata.mode_changed = metadata.old_executable != metadata.new_executable;

  std::string left_oid;
  std::string right_oid;
  if (SubmodulePointerContent(input.left_content, &left_oid) &&
      SubmodulePointerContent(input.right_content, &right_oid)) {
    metadata.file_kind = CompareSemanticFileKind::Submodule;
    metadata.submodule_pointer_changed = left_oid != right_oid;
    metadata.old_submodule_oid = std::move(left_oid);
    metadata.new_submodule_oid = std::move(right_oid);
    return metadata;
  }

  const auto census_of = [](const std::optional<TextByteCensus>& known, std::string_view text) {
    return known.has_value() ? *known : CensusOfBytes(text);
  };
  if (census_of(input.left_census, input.left_content).LooksBinary() ||
      census_of(input.right_census, input.right_content).LooksBinary()) {
    metadata.file_kind = CompareSemanticFileKind::Binary;
    return metadata;
  }

  metadata.line_ending_only = LineEndingOnlyChange(input.left_content, input.right_content);
  return metadata;
}

}
