#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "workspace/markdown/MarkdownImages.h"
#include "workspace/markdown/MarkdownLayout.h"

namespace microide::workspace {

using MarkdownMaterialize = std::function<void(std::string&)>;

struct MarkdownViewJob {
  std::uint64_t revision = 0;
  MarkdownLayoutMetrics metrics;
  std::uint64_t images_revision = 0;
  MarkdownMaterialize materialize;
  std::shared_ptr<const MarkdownDocument> parsed;
  std::shared_ptr<const MarkdownPlace> place;
  std::shared_ptr<const MarkdownKnownImages> known_images;
};

struct MarkdownViewJobResult {
  std::uint64_t revision = 0;
  MarkdownLayoutMetrics metrics;
  std::uint64_t images_revision = 0;
  std::shared_ptr<const MarkdownDocument> parsed;
  std::shared_ptr<const MarkdownLayout> layout;
  std::vector<MarkdownImageLoad> image_loads;
};

MarkdownViewJobResult RunMarkdownViewJob(MarkdownViewJob job);

std::optional<std::size_t> RunMarkdownHeadingJob(MarkdownMaterialize materialize, std::string_view slug);

}
