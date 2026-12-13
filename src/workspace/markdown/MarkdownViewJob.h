#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "workspace/markdown/MarkdownLayout.h"

namespace microide::workspace {

using MarkdownMaterialize = std::function<void(std::string&)>;
using MarkdownImageResolver =
    std::function<std::vector<MarkdownImageSlot>(const MarkdownDocument&, const std::filesystem::path&)>;

struct MarkdownViewJob {
  std::uint64_t revision = 0;
  MarkdownLayoutMetrics metrics;
  std::uint64_t images_revision = 0;
  MarkdownMaterialize materialize;
  std::shared_ptr<const MarkdownDocument> parsed;
  std::filesystem::path document;
  MarkdownImageResolver resolve_images;
};

struct MarkdownViewJobResult {
  std::uint64_t revision = 0;
  MarkdownLayoutMetrics metrics;
  std::uint64_t images_revision = 0;
  std::shared_ptr<const MarkdownDocument> parsed;
  std::shared_ptr<const MarkdownLayout> layout;
};

MarkdownViewJobResult RunMarkdownViewJob(MarkdownViewJob job);

}
