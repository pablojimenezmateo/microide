#include "mobile/RecordedTerminalHost.h"

#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

#include "terminal/TerminalHostFrameBuilder.h"
#include "terminal/TerminalHostInput.h"
#include "terminal/TerminalHostWire.h"
#include "terminal/TerminalSession.h"

namespace microide::mobile {

namespace {


std::string ShellQuoted(const std::string& text) {
  std::string quoted = "'";
  for (const char ch : text) {
    if (ch == '\'') {
      quoted += "'\\''";
    } else {
      quoted.push_back(ch);
    }
  }
  quoted.push_back('\'');
  return quoted;
}

class RecordedChannel final : public terminal::TerminalHostChannel {
 public:
  RecordedChannel(terminal::TerminalSession& viewer, std::size_t prefetch_lines)
      : viewer_(&viewer), prefetch_lines_(prefetch_lines) {}

  ~RecordedChannel() override {
    local_.SetOutputObserver({});
    local_.Stop();
  }

  RecordedChannel(const RecordedChannel&) = delete;
  RecordedChannel& operator=(const RecordedChannel&) = delete;

  bool Start(const terminal::HostTerminalSource::OpenRequest& request, const std::filesystem::path& recording,
             const std::filesystem::path& shell, std::string_view after, std::string* error) {
    local_.SetMaxScrollbackLines(request.scrollback_lines);
    local_.Resize(request.rows, request.columns);
    local_.SetOutputObserver([this] { Pump(); });
    const std::string command = "cat " + ShellQuoted(recording.string()) + "; " + std::string(after);
    if (!local_.StartArgv(platform::LocalProcessLauncher(), recording.parent_path(), command, {shell.string()})) {
      if (error != nullptr) {
        *error = local_.start_failure();
      }
      return false;
    }
    return true;
  }

  void Send(const terminal::TerminalInputEvent& event) override {
    std::lock_guard lock(mutex_);
    if (viewer_ == nullptr) {
      return;
    }
    input_wire_.clear();
    terminal::EncodeTerminalInputEvent(input_wire_, event);
    inputs_.clear();
    if (!terminal::DecodeTerminalInputEvents(input_wire_, inputs_)) {
      return;
    }
    for (const terminal::TerminalInputEvent& input : inputs_) {
      last_seq_ = std::max(last_seq_, input.seq);
      output_at_input_ = local_.OutputCount();
      terminal::ApplyHostInput(local_, input);
    }
  }

  void Resize(std::size_t rows, std::size_t columns) override {
    local_.Resize(rows, columns);
    Pump();
  }

  void SetColors(const terminal::TerminalColors& colors) override {
    const std::optional<terminal::TerminalColors> decoded =
        terminal::DecodeTerminalColors(terminal::EncodeTerminalColors(colors));
    if (decoded.has_value()) {
      local_.SetColors(*decoded);
    }
  }

  void Close() override {
    {
      std::lock_guard lock(mutex_);
      viewer_ = nullptr;
    }
    local_.Stop();
  }

  void Detach() override {
    std::lock_guard lock(mutex_);
    viewer_ = nullptr;
  }

  terminal::HostIdentity identity() const override { return {.epoch = "recording", .handle = 1}; }

  std::string host_label() const override { return "recording"; }

  bool FetchHistory(std::uint64_t before, std::size_t count, HistoryDone done) override {
    std::vector<terminal::TerminalLine> lines;
    const std::uint64_t first = local_.CaptureHostHistory(before, count, lines);
    std::string wire;
    terminal::EncodeTerminalLines(wire, lines);
    std::optional<std::vector<terminal::TerminalLine>> decoded = terminal::DecodeTerminalLines(wire, count);
    std::lock_guard lock(mutex_);
    if (viewer_ == nullptr) {
      return false;
    }
    done(first, decoded.has_value() ? std::move(*decoded) : std::vector<terminal::TerminalLine>{});
    return true;
  }

 private:
  void Pump() {
    std::lock_guard lock(mutex_);
    if (viewer_ == nullptr) {
      return;
    }
    local_.CaptureForHost(builder_.capture_from(), builder_.capture_lines_before_screen(prefetch_lines_),
                          builder_.program_status_generation(), capture_);
    const bool answered = last_seq_ > echo_ack_ && capture_.output_count > output_at_input_;
    const std::uint64_t echo_ack = answered ? last_seq_ : echo_ack_;
    if (echo_ack == echo_ack_ && builder_.UpToDate(capture_)) {
      return;
    }
    builder_.Build(capture_, std::numeric_limits<std::size_t>::max(), frame_);
    frame_.echo_ack = echo_ack;
    echo_ack_ = echo_ack;
    frame_wire_.clear();
    terminal::EncodeTerminalHostFrame(frame_wire_, frame_);
    std::optional<terminal::TerminalHostFrame> decoded = terminal::DecodeTerminalHostFrame(frame_wire_);
    if (decoded.has_value()) {
      viewer_->ApplyHostFrame(std::move(*decoded));
    }
  }

  terminal::TerminalSession local_;
  std::mutex mutex_;
  terminal::TerminalSession* viewer_;
  std::size_t prefetch_lines_;
  terminal::TerminalHostFrameBuilder builder_;
  terminal::TerminalSession::HostCapture capture_;
  terminal::TerminalHostFrame frame_;
  std::string frame_wire_;
  std::string input_wire_;
  std::vector<terminal::TerminalInputEvent> inputs_;
  std::uint64_t last_seq_ = 0;
  std::uint64_t echo_ack_ = 0;
  std::uint64_t output_at_input_ = 0;
};

}

RecordedTerminalHost::RecordedTerminalHost(std::filesystem::path recording, std::filesystem::path shell,
                                           std::string after, std::size_t prefetch_lines)
    : recording_(std::move(recording)),
      shell_(std::move(shell)),
      after_(std::move(after)),
      prefetch_lines_(prefetch_lines) {}

std::shared_ptr<terminal::TerminalHostChannel> RecordedTerminalHost::OpenTerminal(const OpenRequest& request,
                                                                                  terminal::TerminalSession& session,
                                                                                  std::string* error) const {
  auto channel = std::make_shared<RecordedChannel>(
      session, request.prefetch_lines != 0 ? request.prefetch_lines : prefetch_lines_);
  if (!channel->Start(request, recording_, shell_, after_, error)) {
    return nullptr;
  }
  return channel;
}

std::vector<std::string> RecordedTerminalHost::ResolveArgv(std::vector<std::string> argv) const { return argv; }

std::filesystem::path RecordedTerminalHost::ResolveWorkingDirectory(std::filesystem::path cwd) const { return cwd; }

std::filesystem::path RecordedTerminalHost::LocalPathFromHost(std::filesystem::path host_path) const {
  return host_path;
}

platform::SubprocessResult RecordedTerminalHost::Run(std::vector<std::string>, platform::SubprocessOptions) const {
  return {};
}

}
