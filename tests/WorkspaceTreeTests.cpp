#include "TestSupport.h"

#include "server/WorkspaceTree.h"
#include "server/WorkspaceWatch.h"

#include <algorithm>
#include <mutex>
#include <thread>
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <unistd.h>

namespace microide::tests {
namespace {

using project::remote::ManifestEntryKind;
using project::remote::ManifestRow;
using server::WorkspaceTree;

std::vector<std::string> Paths(const WorkspaceTree::Manifest& manifest) {
  std::vector<std::string> paths;
  for (const ManifestRow& row : *manifest.rows) {
    paths.push_back(row.path);
  }
  return paths;
}

const ManifestRow* Find(const WorkspaceTree::Manifest& manifest, std::string_view path) {
  for (const ManifestRow& row : *manifest.rows) {
    if (row.path == path) {
      return &row;
    }
  }
  return nullptr;
}

void TestWorkspaceTreeGitContentSet() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / ".gitignore", "build/\n");
  WriteFile(root / "src/a.cpp", "int a;\n");
  WriteFile(root / "gone.txt", "soon deleted\n");
  CommitAll(root, "init", "workspace tree");
  WriteFile(root / "untracked.txt", "new\n");
  WriteFile(root / "build/out.o", "ignored\n");
  std::filesystem::remove(root / "gone.txt");

  WorkspaceTree tree(root);
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value(), "a repository's manifest builds: " + error);
  Expect(manifest->git, "the content set came from git");
  Expect(Paths(*manifest) == std::vector<std::string>{".gitignore", "src/a.cpp", "untracked.txt"},
         "tracked + untracked-not-ignored, sorted, without the deleted or ignored file");
  const ManifestRow* a = Find(*manifest, "src/a.cpp");
  Expect(a != nullptr && a->hash == util::HashContent("int a;\n") && a->size == 7 &&
             a->kind == ManifestEntryKind::File,
         "a row carries the BLAKE3 of the file's bytes and its size");
}

void TestWorkspaceTreeAFolderReplacedByALinkTakesItsFilesAway() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / "docs/deep/a.txt", "in the repository\n");
  WriteFile(root / "kept/b.txt", "kept\n");
  CommitAll(root, "init", "workspace tree");
  WriteFile(temp.path() / "elsewhere/deep/a.txt", "outside the repository\n");
  std::filesystem::remove_all(root / "docs");
  std::filesystem::create_directory_symlink(temp.path() / "elsewhere", root / "docs");

  WorkspaceTree tree(root);
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value(), "the manifest builds: " + error);
  Expect(Find(*manifest, "docs/deep/a.txt") == nullptr,
         "git's index still names docs/deep/a.txt, but docs is a link now, so the file behind it is not the repository's");
  Expect(Find(*manifest, "kept/b.txt") != nullptr, "a file in a real folder stays");
}

void TestWorkspaceTreeWalksWithoutGit() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "plain";
  WriteFile(root / "main.c", "x");
  WriteFile(root / "lib/util.c", "y");
  WriteFile(root / "node_modules/dep/index.js", "z");
  WorkspaceTree tree(root);
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value() && !manifest->git, "a plain directory walks: " + error);
  Expect(Paths(*manifest) == std::vector<std::string>{"lib/util.c", "main.c"},
         "the walk uses the scanner's skip rules (node_modules is not content)");
}

void TestWorkspaceTreeWriteTemporariesAreNotContent() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "plain";
  WriteFile(root / "a.txt", "a\n");
  const std::string live = ".a.txt.microide-" + std::to_string(::getpid()) + "-7.tmp";
  const std::string abandoned = "sub/.b.txt.microide-2147483646-0.tmp";
  WriteFile(root / live, "half");
  WriteFile(root / abandoned, "half");
  WorkspaceTree tree(root);
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value(), "the walk builds: " + error);
  Expect(Paths(*manifest) == std::vector<std::string>{"a.txt"}, "neither temporary is listed");
  Expect(std::filesystem::exists(root / live), "a live writer's temporary is left alone");
  Expect(!std::filesystem::exists(root / abandoned), "an abandoned one is removed");

  const std::string arriving = ".c.txt.microide-" + std::to_string(::getpid()) + "-8.tmp";
  WriteFile(root / arriving, "half");
  WriteFile(root / "c.txt", "c\n");
  const auto updated = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {arriving, "c.txt"}}, &error);
  Expect(updated.has_value(), "the update builds: " + error);
  Expect(Paths(*updated) == std::vector<std::string>{"a.txt", "c.txt"},
         "a watch update does not list a temporary it names either");
}

void TestWorkspaceTreeAnAbsoluteLinkFollowsTheFileItNames() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "plain";
  WriteFile(root / "CMakeLists.txt", "project(a)\n");
  std::filesystem::create_directories(root / "qa-ext");
  std::filesystem::create_symlink(root / "CMakeLists.txt", root / "qa-ext/link1");
  std::filesystem::create_symlink(root / "later.txt", root / "qa-ext/link2");
  WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value(), "the walk builds: " + error);
  const ManifestRow* link = Find(*manifest, "qa-ext/link1");
  Expect(link != nullptr && link->kind == ManifestEntryKind::File &&
             link->hash == util::HashContent("project(a)\n"),
         "the absolute link is shipped as the file it names");
  Expect(Find(*manifest, "qa-ext/link2") == nullptr, "a dangling link is not listed");

  WriteFile(root / "CMakeLists.txt", "project(b)\n");
  WriteFile(root / "later.txt", "here now\n");
  const auto updated =
      tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"CMakeLists.txt", "later.txt"}}, &error);
  Expect(updated.has_value(), "the update builds: " + error);
  link = Find(*updated, "qa-ext/link1");
  Expect(link != nullptr && link->hash == util::HashContent("project(b)\n"),
         "the link's row follows the file it names");
  const ManifestRow* appeared = Find(*updated, "qa-ext/link2");
  Expect(appeared != nullptr && appeared->hash == util::HashContent("here now\n"),
         "the link whose target appeared is listed, as that file");
}

void TestWorkspaceTreeAnAbsoluteLinkFollowsTheChainItNames() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "plain";
  WriteFile(root / "qa-weird/crlf.txt", "first\r\n");
  WriteFile(root / "qa-weird/other.txt", "other\n");
  std::filesystem::create_symlink("crlf.txt", root / "qa-weird/link-to-crlf.txt");
  std::filesystem::create_directories(root / "qa-ext");
  std::filesystem::create_symlink(root / "qa-weird/link-to-crlf.txt", root / "qa-ext/link1");
  WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value(), "the walk builds: " + error);
  const ManifestRow* link = Find(*manifest, "qa-ext/link1");
  Expect(link != nullptr && link->kind == ManifestEntryKind::File &&
             link->hash == util::HashContent("first\r\n"),
         "the absolute link is shipped as the file at the end of its chain");

  WriteFile(root / "qa-weird/crlf.txt", "rewritten\n");
  auto updated = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"qa-weird/crlf.txt"}}, &error);
  Expect(updated.has_value(), "the update builds: " + error);
  link = Find(*updated, "qa-ext/link1");
  Expect(link != nullptr && link->hash == util::HashContent("rewritten\n"),
         "a change to the file at the end of the chain reaches the link's row");

  std::filesystem::remove(root / "qa-weird/link-to-crlf.txt");
  std::filesystem::create_symlink("other.txt", root / "qa-weird/link-to-crlf.txt");
  updated = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"qa-weird/link-to-crlf.txt"}}, &error);
  Expect(updated.has_value(), "the update builds: " + error);
  link = Find(*updated, "qa-ext/link1");
  Expect(link != nullptr && link->hash == util::HashContent("other\n"),
         "re-pointing a link in the middle reaches the link's row");
  WriteFile(root / "qa-weird/other.txt", "other, later\n");
  updated = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"qa-weird/other.txt"}}, &error);
  link = Find(*updated, "qa-ext/link1");
  Expect(updated.has_value() && link != nullptr && link->hash == util::HashContent("other, later\n"),
         "and from then on the new end of the chain is followed");
}

void TestWorkspaceTreeALinkMadeDanglingByAnUpdateIsListedWhenItsFileReturns() {
  for (const bool dir_reported : {false, true}) {
    TemporaryDirectory temp;
    const std::filesystem::path root = temp.path() / "repo";
    InitializeGitRepo(root);
    WriteFile(root / "qa-weird/mixed.txt", "mixed\n");
    CommitAll(root, "init", "dangling link");
    WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
    std::string error;
    Expect(tree.BuildManifest(&error).has_value(), "the walk builds: " + error);

    std::filesystem::remove(root / "qa-weird/mixed.txt");
    Expect(tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"qa-weird/mixed.txt"}}, &error).has_value(),
           "the deletion updates: " + error);
    std::filesystem::create_directories(root / "qa-ext");
    std::filesystem::create_symlink(root / "qa-weird/mixed.txt", root / "qa-ext/link1");
    WorkspaceTree::Changes made;
    made.touched = dir_reported ? std::vector<std::string>{"qa-ext"} : std::vector<std::string>{"qa-ext/link1"};
    auto updated = tree.UpdateManifest(made, &error);
    Expect(updated.has_value(), "the link's creation updates: " + error);
    Expect(Find(*updated, "qa-ext/link1") == nullptr, "the dangling link is not listed");

    WriteFile(root / "qa-weird/mixed.txt", "back again\n");
    updated = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"qa-weird/mixed.txt"}}, &error);
    Expect(updated.has_value(), "the return updates: " + error);
    const ManifestRow* link = Find(*updated, "qa-ext/link1");
    Expect(link != nullptr && link->hash == util::HashContent("back again\n"),
           std::string("the link is listed, as the file, once it returns (directory reported: ") +
               (dir_reported ? "yes" : "no") + ")");
  }
}

void TestWorkspaceTreeHashCache() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "plain";
  for (int i = 0; i < 100; ++i) {
    WriteFile(root / ("f" + std::to_string(i) + ".txt"), std::string(1000 + i, 'a'));
  }
  WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
  std::string error;
  const auto first = tree.BuildManifest(&error);
  Expect(first.has_value() && tree.last_hashed_files() == 100, "a cold tree hashes every file");
  const auto second = tree.BuildManifest(&error);
  Expect(second.has_value() && tree.last_hashed_files() == 0, "an unchanged tree hashes nothing");
  Expect(*second->rows == *first->rows, "and reports the same rows");
  Expect(second->id > first->id, "each manifest has a new id");
  WriteFile(root / "f7.txt", "changed");
  const auto third = tree.BuildManifest(&error);
  Expect(third.has_value() && tree.last_hashed_files() == 1, "one changed file is one hash");
  const ManifestRow* changed = Find(*third, "f7.txt");
  Expect(changed != nullptr && changed->hash == util::HashContent("changed"),
         "the changed file's row has the new hash");
}

void TestWorkspaceTreeDoesNotTrustARacyCacheEntry() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "plain";
  WriteFile(root / "hot.txt", "one\n");
  WorkspaceTree tree(root);
  std::string error;
  Expect(tree.BuildManifest(&error).has_value() && tree.last_hashed_files() == 1, "hashed once");
  Expect(tree.BuildManifest(&error).has_value() && tree.last_hashed_files() == 1,
         "and again: a just-written file is not served from the cache");
  WriteFile(root / "hot.txt", "two\n");
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value() && (*manifest->rows)[0].hash == util::HashContent("two\n"),
         "a same-size rewrite is seen at once");
}

void TestWorkspaceTreeIncrementalUpdateMatchesAFullBuild() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / ".gitignore", "*.log\n");
  for (int i = 0; i < 50; ++i) {
    WriteFile(root / "src" / ("f" + std::to_string(i) + ".c"), "int f" + std::to_string(i) + ";\n");
  }
  WriteFile(root / "doomed/a.c", "a");
  WriteFile(root / "doomed/b.c", "b");
  CommitAll(root, "init", "incremental");
  WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
  std::string error;
  Expect(tree.BuildManifest(&error).has_value(), "built: " + error);

  WriteFile(root / "src/f3.c", "changed\n");
  WriteFile(root / "src/new.c", "new\n");
  WriteFile(root / "debug.log", "ignored\n");
  std::filesystem::remove(root / "src/f7.c");
  std::filesystem::remove_all(root / "doomed");
  const auto updated = tree.UpdateManifest(
      WorkspaceTree::Changes{.touched = {"src/f3.c", "src/new.c", "debug.log", "src/f7.c", "doomed"},
                             .deleted_directories = {"doomed"}},
      &error);
  Expect(updated.has_value() && !tree.last_update_relisted(), "an incremental update: " + error);
  Expect(tree.last_hashed_files() == 2, "only the changed and the new file are hashed");
  WorkspaceTree fresh(root);
  const auto full = fresh.BuildManifest(&error);
  Expect(full.has_value() && *updated->rows == *full->rows,
         "the same rows as a full build: the ignored file out, the deleted ones gone");

  WriteFile(root / ".gitignore", "*.log\nsrc/new.c\n");
  const auto after_rules = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {".gitignore"}}, &error);
  Expect(after_rules.has_value() && tree.last_update_relisted(),
         "a .gitignore edit rebuilds: membership rules changed");
  Expect(std::none_of(after_rules->rows->begin(), after_rules->rows->end(),
                      [](const ManifestRow& row) { return row.path == "src/new.c"; }),
         "and a newly ignored untracked file leaves the set");
}

void TestWorkspaceTreeCachePersists() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "plain";
  for (int i = 0; i < 20; ++i) {
    WriteFile(root / ("f" + std::to_string(i)), std::string(100 + i, 'p'));
  }
  const WorkspaceTree::Options options{.racy_window_ns = 0, .cache_path = temp.path() / "cache" / "c"};
  std::string error;
  {
    WorkspaceTree tree(root, options);
    Expect(tree.BuildManifest(&error).has_value() && tree.last_hashed_files() == 20, "a cold build");
  }
  WorkspaceTree again(root, options);
  Expect(again.BuildManifest(&error).has_value() && again.last_hashed_files() == 0,
         "a new process with the saved cache hashes nothing");
  WorkspaceTree other(temp.path(), options);
  Expect(other.BuildManifest(&error).has_value() && other.last_hashed_files() > 0,
         "a cache saved for another root is not used");
}

void TestWorkspaceTreeListsAFileItCannotReadAsUnreadable() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "plain";
  WriteFile(root / "a.txt", "a");
  WriteFile(root / "b.txt", "b");
  WriteFile(root / "c.txt", "ccc");
  std::filesystem::permissions(root / "c.txt", std::filesystem::perms::none);
  if (::access((root / "c.txt").c_str(), R_OK) == 0) {
    return;
  }
  WorkspaceTree tree(root);
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value() && Paths(*manifest) == std::vector<std::string>{"a.txt", "b.txt", "c.txt"},
         "the unreadable file is listed with the others");
  const ManifestRow* listed = Find(*manifest, "c.txt");
  Expect(listed != nullptr && listed->kind == ManifestEntryKind::Unreadable && listed->size == 3 &&
             listed->mode == 0 && listed->hash == util::ContentHash{},
         "as unreadable, with its size and mode and no hash");
  Expect(Find(*manifest, "a.txt")->kind == ManifestEntryKind::File, "a readable file is a file");
  std::filesystem::permissions(root / "c.txt", std::filesystem::perms::owner_all);
  const auto updated = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"c.txt"}}, &error);
  Expect(updated.has_value() && Find(*updated, "c.txt") != nullptr &&
             Find(*updated, "c.txt")->kind == ManifestEntryKind::File &&
             Find(*updated, "c.txt")->hash == util::HashContent("ccc"),
         "readable again, a watch update lists it with its hash");
  std::filesystem::permissions(root / "c.txt", std::filesystem::perms::none);
  const auto again = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"c.txt"}}, &error);
  Expect(again.has_value() && Find(*again, "c.txt") != nullptr &&
             Find(*again, "c.txt")->kind == ManifestEntryKind::Unreadable,
         "and unreadable again, a watch update lists it as unreadable, not the cached hash");
  std::filesystem::remove(root / "c.txt");
  const auto gone = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"c.txt"}}, &error);
  Expect(gone.has_value() && Paths(*gone) == std::vector<std::string>{"a.txt", "b.txt"},
         "a file that is gone is not listed");
}

void TestWorkspaceTreeFailsLoudly() {
  TemporaryDirectory temp;
  WorkspaceTree missing(temp.path() / "nope");
  std::string error;
  Expect(!missing.BuildManifest(&error).has_value() && !error.empty(),
         "a missing root is an error, not zero files");

  const std::filesystem::path root = temp.path() / "big";
  for (int i = 0; i < 12; ++i) {
    WriteFile(root / ("f" + std::to_string(i)), "x");
  }
  WorkspaceTree capped(root, WorkspaceTree::Options{.max_files = 10});
  error.clear();
  Expect(!capped.BuildManifest(&error).has_value() &&
             error.find("remote.max_manifest_files") != std::string::npos,
         "a set over the limit fails naming the setting, never truncates");

  WorkspaceTree cancelled(root);
  error.clear();
  Expect(!cancelled.BuildManifest(&error, [] { return true; }).has_value() && error == "cancelled",
         "a cancelled build reports cancelled");
}

void TestWorkspaceTreeListsAgainAfterAFailedUpdate() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / "a.txt", "a\n");
  CommitAll(root, "init", "one file");
  WorkspaceTree tree(root);
  std::string error;
  Expect(tree.BuildManifest(&error).has_value(), "the tree builds: " + error);

  const std::string index = ReadFile(root / ".git/index");
  WriteFile(root / ".git/index", "not an index");
  WriteFile(root / "new.txt", "new\n");
  Expect(!tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"new.txt"}}, &error).has_value(),
         "git cannot list, so the update fails");

  WriteFile(root / ".git/index", index);
  const auto after = tree.UpdateManifest(WorkspaceTree::Changes{}, &error);
  Expect(after.has_value() && Find(*after, "new.txt") != nullptr,
         "the next update brings what the failed one was told: " + error);
}

void TestWorkspaceTreeSymlinks() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "links";
  WriteFile(root / "real.txt", "real");
  WriteFile(temp.path() / "outside.txt", "outside");
  std::filesystem::create_directories(root / "dir");
  std::filesystem::create_symlink("real.txt", root / "inside_link");
  std::filesystem::create_symlink("../../outside.txt", root / "dir/escape_link");
  std::filesystem::create_symlink("/nonexistent/x", root / "dangling");
  WorkspaceTree tree(root);
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value(), "a tree with links builds: " + error);
  const ManifestRow* inside = Find(*manifest, "inside_link");
  Expect(inside != nullptr && inside->kind == ManifestEntryKind::Symlink &&
             inside->link_target == "real.txt",
         "a link inside the root is a link row");
  const ManifestRow* escape = Find(*manifest, "dir/escape_link");
  Expect(escape != nullptr && escape->kind == ManifestEntryKind::File &&
             escape->hash == util::HashContent("outside"),
         "a link out of the root ships the file it names");
  Expect(Find(*manifest, "dangling") == nullptr, "a dangling out-of-root link is not content");
}

void TestWorkspaceTreeDescendsIntoSubmodules() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / "top.c", "top");
  const std::filesystem::path sub = root / "vendor/lib";
  InitializeGitRepo(sub);
  WriteFile(sub / ".gitignore", "*.o\n");
  WriteFile(sub / "lib.c", "lib");
  WriteFile(sub / "lib.o", "object");
  CommitAll(sub, "sub", "submodule");
  CommitAll(root, "init", "with gitlink");
  WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value(), "a tree with a submodule builds: " + error);
  Expect(Paths(*manifest) == std::vector<std::string>{"top.c", "vendor/lib", "vendor/lib/.gitignore",
                                                      "vendor/lib/lib.c"},
         "the submodule's own content set, its ignored object file left out");
  const ManifestRow* link = Find(*manifest, "vendor/lib");
  Expect(link != nullptr && link->kind == ManifestEntryKind::Submodule, "the gitlink stays a row");

  WriteFile(sub / "new.c", "new");
  WriteFile(sub / "new.o", "ignored by the submodule");
  const auto updated = tree.UpdateManifest(
      WorkspaceTree::Changes{.touched = {"vendor/lib/new.c", "vendor/lib/new.o"}}, &error);
  Expect(updated.has_value() && !tree.last_update_relisted(), "an incremental update: " + error);
  Expect(Find(*updated, "vendor/lib/new.c") != nullptr && Find(*updated, "vendor/lib/new.o") == nullptr,
         "the submodule's repository admits its new file and refuses its ignored one");
}

void TestWorkspaceTreeAdmitsASubmoduleCheckedOutAfterItWasListed() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / "top.c", "top");
  const std::filesystem::path sub = root / "vendor/lib";
  InitializeGitRepo(sub);
  WriteFile(sub / "lib.c", "lib");
  CommitAll(sub, "sub", "submodule");
  CommitAll(root, "init", "with gitlink");
  const std::filesystem::path parked = temp.path() / "parked";
  std::filesystem::rename(sub, parked);
  std::filesystem::create_directories(sub);
  WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value(), "a tree with an emptied submodule builds: " + error);
  Expect(Find(*manifest, "top.c") != nullptr && Find(*manifest, "vendor/lib/lib.c") == nullptr,
         "an emptied submodule lists none of its files");

  std::filesystem::remove(sub);
  std::filesystem::rename(parked, sub);
  const auto updated = tree.UpdateManifest(
      WorkspaceTree::Changes{.touched = {"vendor/lib/.git", "vendor/lib/lib.c"}}, &error);
  Expect(updated.has_value() && !tree.last_update_relisted(), "an incremental update: " + error);
  Expect(updated.has_value() && Find(*updated, "vendor/lib/lib.c") != nullptr,
         "a submodule checked out after the listing admits its files");
  const ManifestRow* link = updated.has_value() ? Find(*updated, "vendor/lib") : nullptr;
  Expect(link != nullptr && link->kind == ManifestEntryKind::Submodule,
         "and its gitlink row says it is a submodule again");

  WriteFile(sub / "more.c", "more");
  const auto later =
      tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"vendor/lib/more.c"}}, &error);
  Expect(later.has_value() && Find(*later, "vendor/lib/more.c") != nullptr,
         "and its own repository is asked about what changes inside it afterwards");
}

struct WatchReports {
  std::mutex mutex;
  std::vector<std::string> touched;
  std::vector<std::string> deleted_directories;
  int relists = 0;

  std::function<void(WorkspaceTree::Changes)> Collect() {
    return [this](WorkspaceTree::Changes changes) {
      std::lock_guard lock(mutex);
      relists += changes.full ? 1 : 0;
      touched.insert(touched.end(), changes.touched.begin(), changes.touched.end());
      deleted_directories.insert(deleted_directories.end(), changes.deleted_directories.begin(),
                                 changes.deleted_directories.end());
    };
  }

  int Count(std::string_view path) {
    std::lock_guard lock(mutex);
    return static_cast<int>(std::ranges::count(touched, path));
  }

  bool DeletedDirectory(std::string_view path) {
    std::lock_guard lock(mutex);
    return std::ranges::find(deleted_directories, path) != deleted_directories.end();
  }

  int Relists() {
    std::lock_guard lock(mutex);
    return relists;
  }

  bool WaitForCount(std::string_view path, int count) {
    return WaitUntil([&] { return Count(path) >= count; }, std::chrono::seconds(30));
  }
};

constexpr server::WorkspaceWatch::Options kQuickWatch{.quiet = std::chrono::milliseconds(10),
                                                       .max_delay = std::chrono::milliseconds(50)};

void TestWorkspaceWatchFollowsEveryMemberOfALargeSkippedTree() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / "src/a.c", "a");
  constexpr int kMembers = 4200;
  const auto member = [](int index) {
    std::string digits = std::to_string(index);
    return "out/gen_" + std::string(4 - digits.size(), '0') + digits + ".txt";
  };
  for (int index = 0; index < kMembers; ++index) {
    WriteFile(root / member(index), "one\n");
  }
  CommitAll(root, "init", "a committed output tree");
  WorkspaceTree tree(root);
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  const std::string last = member(kMembers - 1);
  Expect(manifest.has_value() && Find(*manifest, last) != nullptr,
         "every file of the committed output tree is content: " + error);

  WatchReports reports;
  server::WorkspaceWatch watch(root, kQuickWatch, reports.Collect());
  watch.FollowMembersOf(tree);
  Expect(reports.WaitForCount(member(0), 1), "the first member is followed");
  const int before = reports.Count(last);
  WriteFile(root / last, "two, longer\n");
  Expect(reports.WaitForCount(last, before + 1),
         "a host edit to the last of 4,200 members under a skipped directory is reported: no member is "
         "dropped at a cap");
}

void TestWorkspaceWatchFollowsTrackedFilesInDirectoriesItsFilterSkips() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / "src/a.c", "a");
  WriteFile(root / "build/gen.sh", "echo one\n");
  WriteFile(root / "build/deep/inner/tool.sh", "echo one\n");
  CommitAll(root, "init", "tracked build scripts");
  WorkspaceTree tree(root);
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  Expect(manifest.has_value() && Find(*manifest, "build/gen.sh") != nullptr,
         "the tracked build script is content: " + error);
  const WorkspaceTree::FilteredMembers filtered = tree.MembersTheTraversalFilterDrops();
  Expect(filtered.in_skipped_directories == std::vector<std::string>{"build/deep/inner/tool.sh", "build/gen.sh"},
         "the members under a directory the watch's filter skips");
  Expect(filtered.skipped_directories == std::vector<std::string>{"build", "build/deep", "build/deep/inner"},
         "and every skipped directory on the way to one");

  WatchReports reports;
  server::WorkspaceWatch watch(root, kQuickWatch, reports.Collect());
  watch.FollowMembersOf(tree);
  Expect(reports.WaitForCount("build/gen.sh", 1) && reports.WaitForCount("build/deep/inner/tool.sh", 1),
         "a member newly followed is reported once its directory is watched: it may have changed since it "
         "was listed");

  WriteFile(root / "build/out.o", "an object file git does not track\n");
  WriteFile(root / "build/deep/inner/tool.sh", "echo two, longer\n");
  WriteFile(root / "build/gen.sh", "echo two, longer\n");
  Expect(reports.WaitForCount("build/gen.sh", 2) && reports.WaitForCount("build/deep/inner/tool.sh", 2),
         "a host edit to a tracked file under a skipped directory is reported by its event");
  Expect(reports.Count("build/out.o") == 0, "and an untracked file beside it is not");

  WriteFile(root / "build/late/added.sh", "echo late\n");
  Expect(RunGitCommand(root, {"add", "build/late/added.sh"}) == 0, "git tracks a file in a new skipped directory");
  const auto updated = tree.UpdateManifest(WorkspaceTree::Changes{.repository_changed = true}, &error);
  Expect(updated.has_value() && Find(*updated, "build/late/added.sh") != nullptr,
         "the member tracked later is content: " + error);
  watch.FollowMembersOf(tree);
  Expect(reports.WaitForCount("build/late/added.sh", 1), "and is followed from then on");
  WriteFile(root / "build/late/added.sh", "echo late, edited\n");
  Expect(reports.WaitForCount("build/late/added.sh", 2), "so its next edit is reported");

  std::filesystem::rename(root / "build/deep", root / "build/moved");
  Expect(WaitUntil([&] { return reports.DeletedDirectory("build/deep"); }, std::chrono::seconds(30)),
         "a skipped directory moved away takes its members with it, and the watch says so");
  const auto relisted = tree.UpdateManifest(WorkspaceTree::Changes{.full = true}, &error);
  Expect(relisted.has_value() && Find(*relisted, "build/deep/inner/tool.sh") == nullptr,
         "the relist drops the member that is gone: " + error);
  Expect(std::ranges::binary_search(tree.MembersTheTraversalFilterDrops().in_skipped_directories,
                                    "build/deep/inner/tool.sh"),
         "git still tracks it, so the tree still names it for the watch");
  watch.FollowMembersOf(tree);
  const int relists = reports.Relists();
  std::filesystem::rename(root / "build/moved", root / "build/deep");
  Expect(WaitUntil([&] { return reports.Relists() > relists; }, std::chrono::seconds(30)),
         "the directory coming back asks for a relist, though no relist since has seen its member on disk");
  const auto restored = tree.UpdateManifest(WorkspaceTree::Changes{.full = true}, &error);
  Expect(restored.has_value() && Find(*restored, "build/deep/inner/tool.sh") != nullptr,
         "and that relist lists it again: " + error);
}

void TestWorkspaceWatchReportsTrackedFilesItsFilterIgnores() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / ".gitignore", "/corpus/*\n!/corpus/seed_*\n");
  WriteFile(root / "corpus/seed_a.md", "seed\n");
  WriteFile(root / "corpus/kept.md", "base\n");
  CommitAll(root, "init", "seed");
  Expect(RunGitCommand(root, {"add", "-f", "corpus/kept.md"}) == 0, "the index takes the ignored file");
  CommitAll(root, "force", "kept");
  WriteFile(root / "corpus/untracked.md", "ignored and untracked\n");
  WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
  std::string error;
  const auto manifest = tree.BuildManifest(&error);
  const ManifestRow* before = manifest.has_value() ? Find(*manifest, "corpus/kept.md") : nullptr;
  Expect(before != nullptr, "a tracked file that .gitignore matches is content: " + error);
  const util::ContentHash base = before != nullptr ? before->hash : util::ContentHash{};
  const WorkspaceTree::FilteredMembers filtered = tree.MembersTheTraversalFilterDrops();
  Expect(filtered.ignored == std::vector<std::string>{"corpus/kept.md"},
         "and the one member the watch's ignore filter would drop");
  Expect(filtered.in_skipped_directories.empty() && filtered.skipped_directories.empty(),
         "its directory is watched already");

  std::mutex mutex;
  std::vector<std::string> touched;
  bool listed = false;
  server::WorkspaceWatch watch(root,
                               server::WorkspaceWatch::Options{.quiet = std::chrono::milliseconds(10),
                                                               .max_delay = std::chrono::milliseconds(50)},
                               [&](WorkspaceTree::Changes changes) {
                                 std::lock_guard lock(mutex);
                                 listed = listed || changes.full;
                                 touched.insert(touched.end(), changes.touched.begin(), changes.touched.end());
                               });
  watch.FollowMembersOf(tree);
  const auto seen = [&](std::string_view path) {
    std::lock_guard lock(mutex);
    return std::find(touched.begin(), touched.end(), path) != touched.end();
  };
  Expect(WaitUntil(
             [&] {
               std::lock_guard lock(mutex);
               return listed;
             },
             std::chrono::seconds(10), std::chrono::milliseconds(10)),
         "the watch's startup listing arrives once its directories are watched");
  WriteFile(root / "corpus/untracked.md", "still ignored\n");
  WriteFile(root / "corpus/kept.md", "base\nan agent's edit\n");
  Expect(WaitUntil([&] { return seen("corpus/kept.md"); }, std::chrono::seconds(10), std::chrono::milliseconds(10)),
         "the host's edit to it is reported by its event");
  Expect(!seen("corpus/untracked.md"), "an ignored file git does not track stays unreported");

  const auto after = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"corpus/kept.md"}}, &error);
  const ManifestRow* row = after.has_value() ? Find(*after, "corpus/kept.md") : nullptr;
  Expect(row != nullptr && row->hash != base, "and the next manifest carries its new content: " + error);
}

void TestWorkspaceWatchTheStartupListingAsksForARelist() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  WriteFile(root / "src/a.c", "a");

  std::mutex mutex;
  bool relist = false;
  server::WorkspaceWatch watch(root,
                               server::WorkspaceWatch::Options{.quiet = std::chrono::milliseconds(10),
                                                               .max_delay = std::chrono::milliseconds(50)},
                               [&](WorkspaceTree::Changes changes) {
                                 std::lock_guard lock(mutex);
                                 relist = relist || changes.full;
                               });
  Expect(WaitUntil(
             [&] {
               std::lock_guard lock(mutex);
               return relist;
             },
             std::chrono::seconds(10), std::chrono::milliseconds(10)),
         "the watch's first listing asks for a relist: a change made after the watch was asked for and "
         "before its directories were watched is in no event, only in a relist after they are");
}

void TestWorkspaceWatchARepositoryMadeInAFolderRelistsItsFilesOutOfTheContentSet() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  WriteFile(root / "tracked.c", "t");
  WriteFile(root / "sub/a.txt", "a");
  WriteFile(root / "sub/b.txt", "b");
  Expect(RunGitCommand(root, {"init", "-q"}) == 0 && RunGitCommand(root, {"add", "tracked.c"}) == 0,
         "the served folder is a repository with an untracked folder");

  WorkspaceTree tree(root);
  std::mutex mutex;
  int relists = 0;
  server::WorkspaceWatch watch(root,
                               server::WorkspaceWatch::Options{.quiet = std::chrono::milliseconds(10),
                                                               .max_delay = std::chrono::milliseconds(50)},
                               [&](WorkspaceTree::Changes changes) {
                                 std::lock_guard lock(mutex);
                                 relists += changes.full ? 1 : 0;
                               });
  const auto relisted = [&](int count) {
    return WaitUntil(
        [&] {
          std::lock_guard lock(mutex);
          return relists >= count;
        },
        std::chrono::seconds(10), std::chrono::milliseconds(10));
  };
  const auto listed = [&](std::string_view path) {
    std::string error;
    const std::optional<WorkspaceTree::Manifest> manifest = tree.UpdateManifest({.full = true}, &error);
    Expect(manifest.has_value(), "the tree lists: " + error);
    return manifest.has_value() && Find(*manifest, path) != nullptr;
  };
  Expect(relisted(1), "the watch's first listing");
  Expect(listed("sub/a.txt") && listed("sub/b.txt"), "the untracked folder's files are content");

  Expect(RunGitCommand(root / "sub", {"init", "-q"}) == 0, "git init in the folder");
  Expect(relisted(2),
         "a repository made in a folder of the served tree asks for a relist (soak 4399652f0e70: the watch said "
         "nothing, and the host kept listing the folder's files for 19 s)");
  Expect(!listed("sub/a.txt") && !listed("sub/b.txt") && listed("sub"),
         "and the relist lists the folder as git does, one row for the nested repository");

  std::filesystem::remove_all(root / "sub/.git");
  Expect(relisted(3), "the repository deleted asks for a relist too");
  Expect(listed("sub/a.txt") && listed("sub/b.txt"), "and its files are content again");
}

void TestWorkspaceWatchAGitignoreEditAsksForARelist() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  WriteFile(root / ".gitignore", "*.log\n");
  WriteFile(root / "src/a.c", "a");

  std::mutex mutex;
  bool relist = false;
  server::WorkspaceWatch watch(root,
                               server::WorkspaceWatch::Options{.quiet = std::chrono::milliseconds(10),
                                                               .max_delay = std::chrono::milliseconds(50)},
                               [&](WorkspaceTree::Changes changes) {
                                 std::lock_guard lock(mutex);
                                 relist = relist || changes.full ||
                                          std::find(changes.touched.begin(), changes.touched.end(),
                                                    ".gitignore") != changes.touched.end();
                               });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  WriteFile(root / ".gitignore", "*.tmp\n");
  Expect(WaitUntil(
             [&] {
               std::lock_guard lock(mutex);
               return relist;
             },
             std::chrono::seconds(10), std::chrono::milliseconds(10)),
         "a .gitignore edit reaches the tree as a change that relists it");
}

}

void TestWorkspaceTreeRelistsWhenOnlyTheIndexMoved() {
  TemporaryDirectory temp;
  const std::filesystem::path root = temp.path() / "repo";
  InitializeGitRepo(root);
  WriteFile(root / ".gitignore", "*.log\n");
  WriteFile(root / "top.c", "top");
  CommitAll(root, "init", "top");
  const std::filesystem::path nested = root / "vendor/lib";
  InitializeGitRepo(nested);
  WriteFile(nested / "lib.c", "lib");
  CommitAll(nested, "nested", "lib");
  WriteFile(root / "build.log", "ignored until it is tracked");
  WorkspaceTree tree(root, WorkspaceTree::Options{.racy_window_ns = 0});
  std::string error;
  const auto before = tree.BuildManifest(&error);
  Expect(before.has_value(), "built: " + error);
  Expect(Paths(*before) == std::vector<std::string>{".gitignore", "top.c", "vendor/lib"},
         "an untracked nested repository is a row that is not descended, an ignored file is out");

  Expect(RunGitCommand(root, {"add", "-f", "build.log", "vendor/lib"}) == 0, "the index takes both");
  const auto joined = tree.UpdateManifest(WorkspaceTree::Changes{.repository_changed = true}, &error);
  Expect(joined.has_value() && tree.last_update_relisted(), "an index change relists: " + error);
  Expect(tree.last_hashed_files() == 2, "and hashes only what joined the content set");
  {
    WorkspaceTree fresh(root);
    const auto full = fresh.BuildManifest(&error);
    Expect(full.has_value() && *joined->rows == *full->rows,
           "the same rows as a full build: the gitlink's files and the force-added file are in");
  }
  Expect(Find(*joined, "vendor/lib/lib.c") != nullptr && Find(*joined, "build.log") != nullptr,
         "paths no write touched are members once the index names them");

  WriteFile(nested / "later.c", "later");
  const auto inside = tree.UpdateManifest(WorkspaceTree::Changes{.touched = {"vendor/lib/later.c"}}, &error);
  Expect(inside.has_value() && Find(*inside, "vendor/lib/later.c") != nullptr,
         "a file made in the new gitlink's checkout is asked of that repository");

  Expect(RunGitCommand(root, {"rm", "-q", "-f", "--cached", "build.log", "vendor/lib"}) == 0, "the index drops both");
  const auto left = tree.UpdateManifest(WorkspaceTree::Changes{.repository_changed = true}, &error);
  Expect(left.has_value() && Paths(*left) == Paths(*before),
         "what the index no longer names leaves the content set: " + error);
}

void RegisterWorkspaceTreeTests(std::vector<TestCase>& tests) {
  AddTest(tests, "WorkspaceTree/GitContentSet", TestWorkspaceTreeGitContentSet);
  AddTest(tests, "WorkspaceTree/WalksWithoutGit", TestWorkspaceTreeWalksWithoutGit);
  AddTest(tests, "WorkspaceTree/HashCache", TestWorkspaceTreeHashCache);
  AddTest(tests, "WorkspaceTree/ALinkMadeDanglingByAnUpdateIsListedWhenItsFileReturns",
          TestWorkspaceTreeALinkMadeDanglingByAnUpdateIsListedWhenItsFileReturns);
  AddTest(tests, "WorkspaceTree/AnAbsoluteLinkFollowsTheFileItNames",
          TestWorkspaceTreeAnAbsoluteLinkFollowsTheFileItNames);
  AddTest(tests, "WorkspaceTree/AnAbsoluteLinkFollowsTheChainItNames",
          TestWorkspaceTreeAnAbsoluteLinkFollowsTheChainItNames);
  AddTest(tests, "WorkspaceTree/WriteTemporariesAreNotContent", TestWorkspaceTreeWriteTemporariesAreNotContent);
  AddTest(tests, "WorkspaceTree/FailsLoudly", TestWorkspaceTreeFailsLoudly);
  AddTest(tests, "WorkspaceTree/AFolderReplacedByALinkTakesItsFilesAway",
          TestWorkspaceTreeAFolderReplacedByALinkTakesItsFilesAway);
  AddTest(tests, "WorkspaceTree/ListsAFileItCannotReadAsUnreadable",
          TestWorkspaceTreeListsAFileItCannotReadAsUnreadable);
  AddTest(tests, "WorkspaceTree/CachePersists", TestWorkspaceTreeCachePersists);
  AddTest(tests, "WorkspaceTree/IncrementalUpdateMatchesAFullBuild",
          TestWorkspaceTreeIncrementalUpdateMatchesAFullBuild);
  AddTest(tests, "WorkspaceTree/DoesNotTrustARacyCacheEntry",
          TestWorkspaceTreeDoesNotTrustARacyCacheEntry);
  AddTest(tests, "WorkspaceTree/Symlinks", TestWorkspaceTreeSymlinks);
  AddTest(tests, "WorkspaceTree/DescendsIntoSubmodules", TestWorkspaceTreeDescendsIntoSubmodules);
  AddTest(tests, "WorkspaceTree/AdmitsASubmoduleCheckedOutAfterItWasListed",
          TestWorkspaceTreeAdmitsASubmoduleCheckedOutAfterItWasListed);
  AddTest(tests, "WorkspaceTree/RelistsWhenOnlyTheIndexMoved", TestWorkspaceTreeRelistsWhenOnlyTheIndexMoved);
  AddTest(tests, "WorkspaceWatch/TheStartupListingAsksForARelist",
          TestWorkspaceWatchTheStartupListingAsksForARelist);
  AddTest(tests, "WorkspaceWatch/AGitignoreEditAsksForARelist",
          TestWorkspaceWatchAGitignoreEditAsksForARelist);
  AddTest(tests, "WorkspaceWatch/FollowsTrackedFilesInDirectoriesItsFilterSkips",
          TestWorkspaceWatchFollowsTrackedFilesInDirectoriesItsFilterSkips);
  AddTest(tests, "WorkspaceWatch/FollowsEveryMemberOfALargeSkippedTree",
          TestWorkspaceWatchFollowsEveryMemberOfALargeSkippedTree);
  AddTest(tests, "WorkspaceTree/ListsAgainAfterAFailedUpdate", TestWorkspaceTreeListsAgainAfterAFailedUpdate);
  AddTest(tests, "WorkspaceWatch/ARepositoryMadeInAFolderRelistsItsFilesOutOfTheContentSet",
          TestWorkspaceWatchARepositoryMadeInAFolderRelistsItsFilesOutOfTheContentSet);
  AddTest(tests, "WorkspaceWatch/ReportsTrackedFilesItsFilterIgnores",
          TestWorkspaceWatchReportsTrackedFilesItsFilterIgnores);
}

}
