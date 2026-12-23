#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string_view>

#include "compare/CompareModel.h"
#include "compare/CompareReviewTypes.h"
#include "project/GitRepositoryState.h"

namespace microide::compare {

struct TextByteCensus {
  std::size_t bytes = 0;
  std::size_t control = 0;
  std::size_t nul = 0;

  bool LooksBinary() const { return nul > 0 || control * 20 > bytes; }
};

TextByteCensus CensusOfBytes(std::string_view text);
TextByteCensus CensusAfterEdit(const TextByteCensus& before, std::string_view old_text, std::string_view new_text);

struct CompareByteCensus {
  CompareTextBuffer left_source;
  TextByteCensus left;
  CompareTextBuffer right_source;
  TextByteCensus right;

  void Follow(const CompareTextBuffer& left_text, const CompareTextBuffer& right_text);
};

struct CompareSemanticMetadataInput {
  std::filesystem::path path;
  std::string_view left_content;
  std::string_view right_content;
  std::optional<TextByteCensus> left_census;
  std::optional<TextByteCensus> right_census;
  std::optional<project::GitRepositoryEntry> git_entry;
  std::optional<std::filesystem::path> old_path;
  bool old_executable = false;
  bool new_executable = false;
};

CompareSemanticFileMetadata InferCompareSemanticFileMetadata(
    const CompareSemanticMetadataInput& input);

}
