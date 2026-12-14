#include "workspace/markdown/MarkdownViewJob.h"

#include <utility>

#include "workspace/markdown/MarkdownLinks.h"

namespace microide::workspace {

namespace {

std::shared_ptr<const MarkdownDocument> ParseMaterialized(MarkdownMaterialize materialize) {
  std::string text;
  materialize(text);
  materialize = nullptr;
  auto parsed = std::make_shared<MarkdownDocument>();
  MarkdownBlockParser parser;
  parser.Parse(text, *parsed);
  return parsed;
}

}

MarkdownViewJobResult RunMarkdownViewJob(MarkdownViewJob job) {
  std::shared_ptr<const MarkdownDocument> parsed =
      job.materialize ? ParseMaterialized(std::exchange(job.materialize, nullptr)) : std::move(job.parsed);
  static const MarkdownKnownImages kNoneKnown;
  MarkdownImageScan images =
      ScanMarkdownImages(*parsed, job.place->document, job.place->scope, job.known_images ? *job.known_images : kNoneKnown);
  std::shared_ptr<const MarkdownLayout> layout = LayOutMarkdown(parsed, job.metrics, std::move(images.slots));
  return MarkdownViewJobResult{.revision = job.revision,
                               .metrics = job.metrics,
                               .images_revision = job.images_revision,
                               .parsed = std::move(parsed),
                               .layout = std::move(layout),
                               .image_loads = std::move(images.loads)};
}


std::optional<std::size_t> RunMarkdownHeadingJob(MarkdownMaterialize materialize, std::string_view slug) {
  const std::shared_ptr<const MarkdownDocument> parsed = ParseMaterialized(std::move(materialize));
  const std::optional<std::uint32_t> block = FindMarkdownHeading(*parsed, slug);
  return block.has_value() ? std::optional<std::size_t>(parsed->blocks[*block].source_first) : std::nullopt;
}

}
