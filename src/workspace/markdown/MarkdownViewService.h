#pragma once

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "util/MainThreadMailbox.h"
#include "util/Waker.h"
#include "workspace/markdown/MarkdownViewJob.h"

namespace microide::render {
class TextRenderer;
}

namespace microide::editor {
class TextViewport;
}

namespace microide::workspace {

struct MarkdownFileOpen {
  std::filesystem::path document;
  std::filesystem::path path;
  int line = 0;
  int column = 0;
};

struct MarkdownHeadingFaces {
  std::unique_ptr<render::TextRenderer> level1;
  std::unique_ptr<render::TextRenderer> level2;
};

class MarkdownViewService {
 public:
  using ViewId = std::uint64_t;
  using Materialize = MarkdownMaterialize;

  static constexpr std::size_t kMaxDocumentBytes = 8u * 1024 * 1024;

  struct Hooks {
    std::function<void(std::function<void()>)> post_job;
    std::function<void()> request_frame;
    std::function<void(MarkdownImageLoad)> request_image;
    std::function<bool(std::string_view)> open_url;
    std::function<void(const MarkdownFileOpen&)> open_file;
    std::function<void(const std::filesystem::path&)> open_with_desktop;
    std::function<void(std::string_view)> post_status;
    std::function<void(std::string_view)> show_destination;
    std::function<bool(std::string_view)> copy_text;
    std::function<bool(std::string)> type_into_terminal;
  };

  struct Source {
    std::uint64_t revision = 0;
    std::size_t bytes = 0;
    std::function<Materialize()> snapshot;
  };

  explicit MarkdownViewService(Hooks hooks);
  ~MarkdownViewService();
  MarkdownViewService(const MarkdownViewService&) = delete;
  MarkdownViewService& operator=(const MarkdownViewService&) = delete;

  void SetWakeChannel(util::WakeChannel channel) { mailbox_->SetWakeChannel(channel); }

  void Open(ViewId id, std::filesystem::path document, MarkdownScope scope);
  void Close(ViewId id);
  void Retain(std::span<const ViewId> live);
  [[nodiscard]] std::size_t ViewCount() const { return views_.size(); }
  [[nodiscard]] const std::filesystem::path* Document(ViewId id) const;

  void Show(ViewId id, const Source& source, const MarkdownLayoutMetrics& metrics, float pane_height);
  void ReflowImages(ViewId id);
  void RefreshImagesOf(std::span<const std::filesystem::path> changed);
  void ReloadMissingImages(ViewId id, std::span<const std::uint64_t> keys, std::uint64_t residency_generation);
  int DrainCompletions();
  [[nodiscard]] bool HasCompletions() const { return mailbox_->PendingCount() > 0; }

  [[nodiscard]] const MarkdownLayout* Layout(ViewId id) const;
  [[nodiscard]] std::shared_ptr<const MarkdownLayout> SharedLayout(ViewId id) const;
  [[nodiscard]] std::uint64_t LayoutGeneration(ViewId id) const;
  [[nodiscard]] bool Busy(ViewId id) const;

  [[nodiscard]] float Scroll(ViewId id) const;
  [[nodiscard]] float MaxScroll(ViewId id) const;
  void ScrollBy(ViewId id, float delta);
  void ScrollTo(ViewId id, float y);
  void ScrollLines(ViewId id, int lines);
  void ScrollPages(ViewId id, int pages);
  void Follow(ViewId id, std::size_t source_first_line);

  [[nodiscard]] std::uint32_t HoveredLink(ViewId id) const;
  bool SetHoveredLink(ViewId id, std::uint32_t link);
  void Activate(ViewId id, std::uint32_t link);
  void FollowFromSource(const editor::TextViewport& source, MarkdownScope scope, std::string_view destination,
                        std::function<void(std::size_t line)> reveal_line);
  void KeepHoverOn(std::span<const ViewId> shown, std::optional<ViewId> closing = std::nullopt);
  [[nodiscard]] MarkdownCodeAction HoveredCodeAction(ViewId id) const;
  bool SetHoveredCodeAction(ViewId id, MarkdownCodeAction action);
  void RunCodeAction(ViewId id, MarkdownCodeAction action);

  void SyncHeadingFaces(const render::TextRenderer& ui, SDL_Renderer* renderer, float scale_x, float scale_y);
  [[nodiscard]] const MarkdownHeadingFaces& HeadingFaces() const { return heading_faces_; }
  [[nodiscard]] bool HeadingFacesLoaded() const { return heading_faces_.level1 != nullptr; }

  [[nodiscard]] std::uint64_t JobsStarted() const { return jobs_started_; }
  [[nodiscard]] std::uint64_t SnapshotsTaken() const { return snapshots_taken_; }

 private:
  struct Request {
    std::uint64_t revision = 0;
    MarkdownLayoutMetrics metrics;
    std::uint64_t images_revision = 0;
    Materialize materialize;
  };
  struct View {
    std::shared_ptr<const MarkdownPlace> place;
    std::shared_ptr<const MarkdownLayout> layout;
    std::shared_ptr<const MarkdownDocument> parsed;
    std::uint64_t parsed_revision = 0;
    std::uint64_t generation = 0;
    bool wanted_once = false;
    std::uint64_t wanted_revision = 0;
    MarkdownLayoutMetrics wanted_metrics;
    std::uint64_t wanted_images = 0;
    bool running = false;
    std::optional<Request> pending;
    float scroll = 0.0f;
    float pane_height = 0.0f;
    std::optional<std::size_t> followed_line;
    bool scrolled_by_user = false;
    std::uint32_t hovered_link = 0;
    MarkdownCodeAction hovered_action;
  };

  static std::string_view DestinationOf(const View& view, std::uint32_t link);
  using HeadingJump = std::function<void(std::string slug)>;
  void Follow(std::shared_ptr<const MarkdownPlace> place, std::string_view destination, const HeadingJump& to_heading);
  void ReportNoHeading(std::string_view slug);
  void StartIfIdle(ViewId id, View& view);
  void Install(ViewId id, MarkdownViewJobResult result);
  void RememberImages(std::vector<MarkdownImageLoad> loads);
  void ClampScroll(View& view);
  void AnchorToSource(View& view);

  Hooks hooks_;
  std::shared_ptr<util::MainThreadMailbox> mailbox_ = std::make_shared<util::MainThreadMailbox>();
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::unordered_map<ViewId, View> views_;
  std::shared_ptr<const MarkdownKnownImages> known_images_ = std::make_shared<const MarkdownKnownImages>();
  std::unordered_map<std::uint64_t, std::uint64_t> reloaded_at_generation_;
  MarkdownHeadingFaces heading_faces_;
  std::uint64_t jobs_started_ = 0;
  std::uint64_t snapshots_taken_ = 0;
};

MarkdownViewService::Source MarkdownViewSourceOf(const editor::TextViewport& viewport);

}
