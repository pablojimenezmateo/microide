#include "workspace/markdown/MarkdownViewJob.h"

#include <utility>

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
  std::vector<MarkdownImageSlot> images =
      job.resolve_images ? job.resolve_images(*parsed, job.document) : std::vector<MarkdownImageSlot>{};
  std::shared_ptr<const MarkdownLayout> layout = LayOutMarkdown(parsed, job.metrics, std::move(images));
  return MarkdownViewJobResult{.revision = job.revision,
                               .metrics = job.metrics,
                               .images_revision = job.images_revision,
                               .parsed = std::move(parsed),
                               .layout = std::move(layout)};
}

}
