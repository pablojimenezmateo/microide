#include "project/remote/RemoteProjectCloser.h"

#include <chrono>
#include <utility>

#include "util/ThreadName.h"

namespace microide::project::remote {

std::function<void()> RemoteProjectCloser::Close(std::unique_ptr<RemoteProject> project,
                                                 std::function<void()> await_writers) {
  project->session().Disconnect();
  std::promise<void> released;
  closing_[project->tree()] = MirrorHandover{.lock = project->lock(), .released = released.get_future().share()};
  const auto session_unused = std::make_shared<std::promise<void>>();
  std::erase_if(closers_, [](const std::future<void>& closer) {
    return closer.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  });
  closers_.push_back(std::async(
      std::launch::async, [project = std::move(project), await_writers = std::move(await_writers),
                           released = std::move(released), unused = session_unused->get_future()]() mutable {
        util::NameCurrentThread("remote-close");
        await_writers();
        project->ReleaseMirror();
        released.set_value();
        unused.wait();
        project.reset();
      }));
  return [session_unused]() { session_unused->set_value(); };
}

MirrorHandover RemoteProjectCloser::HandoverOf(const std::filesystem::path& tree) const {
  const auto closing = closing_.find(tree);
  return closing != closing_.end() ? closing->second : MirrorHandover{};
}

void RemoteProjectCloser::AwaitReleases(const std::chrono::steady_clock::time_point deadline) const {
  for (const auto& [tree, closing] : closing_) {
    (void)tree;
    (void)closing.released.wait_until(deadline);
  }
}

}
