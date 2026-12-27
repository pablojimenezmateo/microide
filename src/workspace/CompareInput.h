#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "util/OwnedText.h"

namespace microide::workspace {

struct DiffSurfacePaint;

struct CompareRenderProjectInputs {
  const DiffSurfacePaint* paint = nullptr;
};


struct CompareInput {
  std::shared_ptr<const util::OwnedText> content;
  std::string label;
  std::filesystem::path path;
  bool editable = false;
};

std::optional<CompareInput> ReadFileCompareInput(const std::filesystem::path& path, bool editable);

}
