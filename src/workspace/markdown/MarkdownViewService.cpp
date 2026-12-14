#include "workspace/markdown/MarkdownViewService.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "editor/TextViewport.h"
#include "render/TextRenderer.h"
#include "workspace/markdown/MarkdownLinks.h"

namespace microide::workspace {

MarkdownViewService::MarkdownViewService(Hooks hooks) : hooks_(std::move(hooks)) {}

MarkdownViewService::~MarkdownViewService() {
  alive_.reset();
  mailbox_->Clear();
}

void MarkdownViewService::Open(ViewId id, std::filesystem::path document, MarkdownScope scope) {
  const bool moved = views_.contains(id);
  View& view = views_[id];
  view.place = std::make_shared<const MarkdownPlace>(MarkdownPlace{.document = std::move(document), .scope = std::move(scope)});
  if (moved) {
    ReflowImages(id);
  }
}

void MarkdownViewService::Close(ViewId id) {
  KeepHoverOn({}, id);
  views_.erase(id);
  if (views_.empty()) {
    heading_faces_ = MarkdownHeadingFaces{};
    known_images_ = std::make_shared<const MarkdownKnownImages>();
    reloaded_at_generation_.clear();
  }
}

void MarkdownViewService::Retain(std::span<const ViewId> live) {
  std::vector<ViewId> gone;
  for (const auto& [id, view] : views_) {
    if (std::find(live.begin(), live.end(), id) == live.end()) {
      gone.push_back(id);
    }
  }
  for (const ViewId id : gone) {
    Close(id);
  }
}

const std::filesystem::path* MarkdownViewService::Document(ViewId id) const {
  const auto found = views_.find(id);
  return found == views_.end() ? nullptr : &found->second.place->document;
}

void MarkdownViewService::Show(ViewId id, const Source& source, const MarkdownLayoutMetrics& metrics,
                               float pane_height) {
  const auto found = views_.find(id);
  if (found == views_.end()) {
    return;
  }
  View& view = found->second;
  view.pane_height = pane_height;
  const bool text_changed = !view.wanted_once || source.revision != view.wanted_revision;
  const bool metrics_changed = !view.wanted_once || !(metrics == view.wanted_metrics);
  if (!text_changed && !metrics_changed) {
    ClampScroll(view);
    return;
  }
  view.wanted_once = true;
  view.wanted_revision = source.revision;
  view.wanted_metrics = metrics;
  if (source.bytes > kMaxDocumentBytes) {
    view.pending.reset();
    view.parsed.reset();
    view.layout = LayOutTooLargeMarkdown(metrics);
    ++view.generation;
    view.scroll = 0.0f;
    return;
  }
  Request request{.revision = source.revision, .metrics = metrics, .images_revision = view.wanted_images};
  if (text_changed) {
    request.materialize = source.snapshot();
    ++snapshots_taken_;
  } else if (view.pending.has_value()) {
    request.materialize = std::move(view.pending->materialize);
  }
  view.pending = std::move(request);
  StartIfIdle(id, view);
}

void MarkdownViewService::ReflowImages(ViewId id) {
  const auto found = views_.find(id);
  if (found == views_.end() || !found->second.wanted_once) {
    return;
  }
  View& view = found->second;
  ++view.wanted_images;
  if (view.pending.has_value()) {
    view.pending->images_revision = view.wanted_images;
  } else {
    view.pending =
        Request{.revision = view.wanted_revision, .metrics = view.wanted_metrics, .images_revision = view.wanted_images};
  }
  StartIfIdle(id, view);
}

void MarkdownViewService::RefreshImagesOf(std::span<const std::filesystem::path> changed) {
  std::vector<ViewId> stale;
  for (const auto& [id, view] : views_) {
    if (view.layout == nullptr) {
      continue;
    }
    const bool shows_changed = std::any_of(view.layout->images.begin(), view.layout->images.end(),
                                           [&](const MarkdownImageSlot& slot) {
                                             return !slot.path.empty() &&
                                                    std::find(changed.begin(), changed.end(),
                                                              std::filesystem::path(slot.path)) != changed.end();
                                           });
    if (shows_changed) {
      stale.push_back(id);
    }
  }
  for (const ViewId id : stale) {
    ReflowImages(id);
  }
}

void MarkdownViewService::ReloadMissingImages(ViewId id, std::span<const std::uint64_t> keys,
                                              std::uint64_t residency_generation) {
  std::shared_ptr<MarkdownKnownImages> known;
  for (const std::uint64_t key : keys) {
    const auto [at, fresh] = reloaded_at_generation_.try_emplace(key, residency_generation);
    if (!fresh && at->second == residency_generation) {
      continue;
    }
    at->second = residency_generation;
    if (!known_images_->contains(key)) {
      continue;
    }
    if (known == nullptr) {
      known = std::make_shared<MarkdownKnownImages>(*known_images_);
    }
    known->erase(key);
  }
  if (known != nullptr) {
    known_images_ = std::move(known);
    ReflowImages(id);
  }
}

void MarkdownViewService::StartIfIdle(ViewId id, View& view) {
  if (view.running || !view.pending.has_value()) {
    return;
  }
  Request request = std::move(*view.pending);
  view.pending.reset();
  if (!request.materialize && (view.parsed == nullptr || view.parsed_revision != request.revision)) {
    return;
  }
  view.running = true;
  ++jobs_started_;
  MarkdownViewJob job{.revision = request.revision,
                      .metrics = request.metrics,
                      .images_revision = request.images_revision,
                      .materialize = std::move(request.materialize),
                      .parsed = view.parsed,
                      .place = view.place,
                      .known_images = known_images_};
  if (job.materialize) {
    job.parsed.reset();
  }
  hooks_.post_job([this, id, job = std::move(job), mailbox = mailbox_, alive = std::weak_ptr<int>(alive_)]() mutable {
    mailbox->Post([this, id, alive = std::move(alive), result = RunMarkdownViewJob(std::move(job))]() mutable {
      if (alive.lock() != nullptr) {
        Install(id, std::move(result));
      }
    });
  });
}

void MarkdownViewService::Install(ViewId id, MarkdownViewJobResult result) {
  const auto found = views_.find(id);
  if (found == views_.end()) {
    return;
  }
  View& view = found->second;
  view.running = false;
  RememberImages(std::move(result.image_loads));
  if (result.revision >= view.parsed_revision) {
    view.parsed = result.parsed;
    view.parsed_revision = result.revision;
  }
  const bool current = result.revision == view.wanted_revision && result.images_revision == view.wanted_images;
  const bool shown_is_off_size = view.layout == nullptr || !(view.layout->metrics == view.wanted_metrics);
  if (result.metrics == view.wanted_metrics && (current || shown_is_off_size)) {
    view.layout = std::move(result.layout);
    ++view.generation;
    if (view.scrolled_by_user) {
      ClampScroll(view);
    } else {
      AnchorToSource(view);
    }
    if (hooks_.request_frame) {
      hooks_.request_frame();
    }
  }
  StartIfIdle(id, view);
}

void MarkdownViewService::RememberImages(std::vector<MarkdownImageLoad> loads) {
  std::shared_ptr<MarkdownKnownImages> known;
  for (MarkdownImageLoad& load : loads) {
    if (known_images_->contains(load.key) || (known != nullptr && known->contains(load.key))) {
      continue;
    }
    if (known == nullptr) {
      known = std::make_shared<MarkdownKnownImages>(*known_images_);
    }
    known->emplace(load.key, load.size);
    if (hooks_.request_image) {
      hooks_.request_image(std::move(load));
    }
  }
  if (known != nullptr) {
    known_images_ = std::move(known);
  }
}

int MarkdownViewService::DrainCompletions() { return mailbox_->Drain(); }

void MarkdownViewService::SyncHeadingFaces(const render::TextRenderer& ui, SDL_Renderer* renderer, float scale_x,
                                           float scale_y) {
  if (views_.empty()) {
    return;
  }
  if (heading_faces_.level1 == nullptr) {
    heading_faces_.level1 = std::make_unique<render::TextRenderer>(ui.backend_pool());
    heading_faces_.level2 = std::make_unique<render::TextRenderer>(ui.backend_pool());
  }
  const render::FontRequest& font = ui.font_request();
  for (const auto& [face, scale] : {std::pair{heading_faces_.level1.get(), 1.5f}, std::pair{heading_faces_.level2.get(), 1.25f}}) {
    (void)face->SetFontFamily(font.family);
    (void)face->SetFontPointSize(std::round(font.point_size * scale));
    face->EnsureInitialized(renderer, scale_x, scale_y);
  }
}

const MarkdownLayout* MarkdownViewService::Layout(ViewId id) const {
  const auto found = views_.find(id);
  return found == views_.end() ? nullptr : found->second.layout.get();
}

std::shared_ptr<const MarkdownLayout> MarkdownViewService::SharedLayout(ViewId id) const {
  const auto found = views_.find(id);
  return found == views_.end() ? nullptr : found->second.layout;
}

std::uint64_t MarkdownViewService::LayoutGeneration(ViewId id) const {
  const auto found = views_.find(id);
  return found == views_.end() ? 0 : found->second.generation;
}

bool MarkdownViewService::Busy(ViewId id) const {
  const auto found = views_.find(id);
  return found != views_.end() && (found->second.running || found->second.pending.has_value());
}

float MarkdownViewService::Scroll(ViewId id) const {
  const auto found = views_.find(id);
  return found == views_.end() ? 0.0f : found->second.scroll;
}

float MarkdownViewService::MaxScroll(ViewId id) const {
  const auto found = views_.find(id);
  if (found == views_.end() || found->second.layout == nullptr) {
    return 0.0f;
  }
  return std::max(0.0f, found->second.layout->height - found->second.pane_height);
}

void MarkdownViewService::ClampScroll(View& view) {
  const float max_scroll = view.layout == nullptr ? 0.0f : std::max(0.0f, view.layout->height - view.pane_height);
  view.scroll = std::clamp(view.scroll, 0.0f, max_scroll);
}

void MarkdownViewService::AnchorToSource(View& view) {
  if (view.layout != nullptr && view.followed_line.has_value()) {
    view.scroll = view.layout->TopOfSourceLine(static_cast<std::uint32_t>(*view.followed_line)).value_or(view.scroll);
  }
  ClampScroll(view);
}

void MarkdownViewService::ScrollBy(ViewId id, float delta) {
  const auto found = views_.find(id);
  if (found != views_.end()) {
    ScrollTo(id, found->second.scroll + delta);
  }
}

void MarkdownViewService::ScrollTo(ViewId id, float y) {
  const auto found = views_.find(id);
  if (found == views_.end()) {
    return;
  }
  View& view = found->second;
  view.scroll = y;
  view.scrolled_by_user = true;
  ClampScroll(view);
}

void MarkdownViewService::ScrollLines(ViewId id, int lines) {
  const auto found = views_.find(id);
  if (found != views_.end() && found->second.layout != nullptr) {
    ScrollBy(id, static_cast<float>(lines) * found->second.layout->metrics.ui.line);
  }
}

void MarkdownViewService::ScrollPages(ViewId id, int pages) {
  const auto found = views_.find(id);
  if (found != views_.end() && found->second.layout != nullptr) {
    const float line = found->second.layout->metrics.ui.line;
    ScrollBy(id, static_cast<float>(pages) * std::max(line, found->second.pane_height - line));
  }
}

void MarkdownViewService::Follow(ViewId id, std::size_t source_first_line) {
  const auto found = views_.find(id);
  if (found == views_.end()) {
    return;
  }
  View& view = found->second;
  if (view.followed_line == source_first_line) {
    return;
  }
  view.followed_line = source_first_line;
  view.scrolled_by_user = false;
  AnchorToSource(view);
}

std::uint32_t MarkdownViewService::HoveredLink(ViewId id) const {
  const auto found = views_.find(id);
  return found == views_.end() ? 0 : found->second.hovered_link;
}

bool MarkdownViewService::SetHoveredLink(ViewId id, std::uint32_t link) {
  bool changed = false;
  std::string_view destination;
  for (auto& [view_id, view] : views_) {
    const std::uint32_t wanted = view_id == id ? link : 0;
    changed = changed || view.hovered_link != wanted;
    view.hovered_link = wanted;
    if (wanted != 0) {
      destination = DestinationOf(view, wanted);
    }
  }
  if (changed && hooks_.show_destination) {
    hooks_.show_destination(destination);
  }
  return changed;
}

void MarkdownViewService::KeepHoverOn(std::span<const ViewId> shown, std::optional<ViewId> closing) {
  for (const auto& [id, view] : views_) {
    const bool kept = std::find(shown.begin(), shown.end(), id) != shown.end() && closing != id;
    if ((view.hovered_link != 0 || view.hovered_action.kind != MarkdownCodeActionKind::None) && !kept) {
      (void)SetHoveredLink(0, 0);
      (void)SetHoveredCodeAction(0, MarkdownCodeAction{});
      return;
    }
  }
}

MarkdownCodeAction MarkdownViewService::HoveredCodeAction(ViewId id) const {
  const auto found = views_.find(id);
  return found == views_.end() ? MarkdownCodeAction{} : found->second.hovered_action;
}

bool MarkdownViewService::SetHoveredCodeAction(ViewId id, MarkdownCodeAction action) {
  bool changed = false;
  for (auto& [view_id, view] : views_) {
    const MarkdownCodeAction wanted = view_id == id ? action : MarkdownCodeAction{};
    changed = changed || view.hovered_action != wanted;
    view.hovered_action = wanted;
  }
  return changed;
}

void MarkdownViewService::RunCodeAction(ViewId id, MarkdownCodeAction action) {
  const auto found = views_.find(id);
  if (found == views_.end() || found->second.layout == nullptr || found->second.layout->document == nullptr) {
    return;
  }
  const MarkdownDocument& document = *found->second.layout->document;
  if (action.block >= document.blocks.size() || document.blocks[action.block].kind != MarkdownBlockKind::Code) {
    return;
  }
  std::string code = document.BlockText(document.blocks[action.block]);
  while (!code.empty() && (code.back() == '\n' || code.back() == '\r')) {
    code.pop_back();
  }
  switch (action.kind) {
    case MarkdownCodeActionKind::Copy:
      hooks_.post_status(hooks_.copy_text && hooks_.copy_text(code) ? "Copied the code block" : "Could not copy the code block");
      return;
    case MarkdownCodeActionKind::PasteToTerminal:
      if (!hooks_.type_into_terminal || !hooks_.type_into_terminal(std::move(code))) {
        hooks_.post_status("No terminal is running to take the code");
      }
      return;
    case MarkdownCodeActionKind::None:
      return;
  }
}

std::string_view MarkdownViewService::DestinationOf(const View& view, std::uint32_t link) {
  if (view.layout == nullptr || view.layout->document == nullptr || link == 0 ||
      link > view.layout->document->text.links.size()) {
    return {};
  }
  return view.layout->document->text.Destination(link);
}

void MarkdownViewService::Activate(ViewId id, std::uint32_t link) {
  const auto found = views_.find(id);
  if (found == views_.end()) {
    return;
  }
  const std::string_view destination = DestinationOf(found->second, link);
  if (destination.empty()) {
    return;
  }
  Follow(found->second.place, destination, [this, id](std::string slug) {
    const auto view = views_.find(id);
    if (view != views_.end()) {
      if (const std::optional<std::uint32_t> block = FindMarkdownHeading(*view->second.layout->document, slug)) {
        if (const std::optional<float> top = view->second.layout->TopOfBlock(*block)) {
          ScrollTo(id, *top);
          hooks_.request_frame();
          return;
        }
      }
    }
    ReportNoHeading(slug);
  });
}

void MarkdownViewService::FollowFromSource(const editor::TextViewport& source, MarkdownScope scope,
                                           std::string_view destination,
                                           std::function<void(std::size_t line)> reveal_line) {
  auto place = std::make_shared<const MarkdownPlace>(MarkdownPlace{.document = source.path(), .scope = std::move(scope)});
  Follow(std::move(place), destination,
         [this, &source, reveal = std::move(reveal_line)](std::string slug) mutable {
           hooks_.post_job([this, materialize = MarkdownViewSourceOf(source).snapshot(), reveal = std::move(reveal),
                            slug = std::move(slug), mailbox = mailbox_,
                            alive = std::weak_ptr<int>(alive_)]() mutable {
             const std::optional<std::size_t> line = RunMarkdownHeadingJob(std::move(materialize), slug);
             mailbox->Post([this, alive = std::move(alive), reveal = std::move(reveal), slug = std::move(slug), line]() {
               if (alive.lock() == nullptr) {
                 return;
               }
               if (line.has_value()) {
                 reveal(*line);
               } else {
                 ReportNoHeading(slug);
               }
             });
           });
         });
}

void MarkdownViewService::ReportNoHeading(std::string_view slug) { hooks_.post_status("No heading #" + std::string(slug)); }

void MarkdownViewService::Follow(std::shared_ptr<const MarkdownPlace> place, std::string_view destination,
                                 const HeadingJump& to_heading) {
  MarkdownLinkTarget target = ClassifyMarkdownLink(destination);
  switch (target.kind) {
    case MarkdownLinkKind::Web:
      if (!hooks_.open_url(target.text)) {
        hooks_.post_status("Cannot open " + target.text);
      }
      return;
    case MarkdownLinkKind::Heading:
      to_heading(std::move(target.text));
      return;
    case MarkdownLinkKind::Unsupported:
      hooks_.post_status("Links of this kind are not opened: " + std::string(destination));
      return;
    case MarkdownLinkKind::File:
      break;
  }
  hooks_.post_job([this, target = std::move(target), destination = std::string(destination), place = std::move(place),
                   mailbox = mailbox_, alive = std::weak_ptr<int>(alive_)]() mutable {
    MarkdownFileLink file = ResolveMarkdownFileLink(target.text, place->document, place->scope);
    mailbox->Post([this, alive = std::move(alive), target = std::move(target), destination = std::move(destination),
                   place = std::move(place), file = std::move(file)]() {
      if (alive.lock() == nullptr) {
        return;
      }
      switch (file.kind) {
        case MarkdownFileLinkKind::Text:
          hooks_.open_file(MarkdownFileOpen{
              .document = place->document, .path = file.path, .line = target.line, .column = target.column});
          return;
        case MarkdownFileLinkKind::Other:
          hooks_.open_with_desktop(file.path);
          return;
        case MarkdownFileLinkKind::Program:
        case MarkdownFileLinkKind::NotFound:
        case MarkdownFileLinkKind::Outside:
          hooks_.post_status(MarkdownLinkRefusal(file.kind, place->scope.kind, destination));
          return;
      }
    });
  });
}

MarkdownViewService::Source MarkdownViewSourceOf(const editor::TextViewport& viewport) {
  return MarkdownViewService::Source{
      .revision = viewport.content_revision(),
      .bytes = viewport.content_bytes(),
      .snapshot =
          [&viewport]() -> MarkdownViewService::Materialize {
            return [snapshot = viewport.SnapshotText().lines](std::string& out) { snapshot.AppendText(out); };
          },
  };
}

}
