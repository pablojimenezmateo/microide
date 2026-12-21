#include "TestSupport.h"
#include "support/NotesHubSession.h"

#include "platform/HostPlatform.h"
#include "project/NotesSyncPolicy.h"
#include "project/remote/RemoteProtocol.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using ContentState = remote::MirrorSyncEngine::ContentState;

constexpr std::string_view kIgnoredFolderNames[] = {"build", "builds", "bin",          "obj",   "out",
                                                     "dist",  "target", "cmake-build-x", "node_modules",
                                                     ".cache", ".venv", ".vs",           "__pycache__"};

bool Holds(const std::filesystem::path& path, std::string_view text) {
  std::error_code error;
  return std::filesystem::is_regular_file(path, error) && ReadFile(path) == text;
}

bool Lists(const std::vector<std::string>& paths, std::string_view path) {
  return std::ranges::find(paths, path) != paths.end();
}

void TestTheNamedRootIsTheHostsOwnNotesFolder() {
  NotesHubSession session;
  std::string error;
  const auto client = session.StartServer(remote::kNotesRootName, &error);
  Expect(client != nullptr, "the server serves the root named notes: " + error);
  if (client == nullptr) {
    return;
  }
  const std::optional<remote::NamedRoot>& named = client->hello().named_root;
  Expect(std::filesystem::is_directory(session.hub), "the host's notes folder is created on first use");
  Expect(named.has_value() && named->name == "notes" &&
             named->path == std::filesystem::canonical(session.hub).string(),
         "the reply names the folder it resolved: " + (named.has_value() ? named->path : std::string("none")));
  Expect(named.has_value() && named->machine_id == platform::MachineId() && !named->machine_id.empty(),
         "and the host's machine id");
  Expect(named.has_value() && !named->old_layout, "a new folder is not in the old layout");
}

void TestAnUnknownNamedRootIsRefused() {
  NotesHubSession session;
  std::string error;
  Expect(session.StartServer("projects", &error) == nullptr && error.find("projects") != std::string::npos,
         "a root name the server does not know is refused: " + error);
  Expect(!std::filesystem::exists(session.hub), "and nothing is created on the host");
}

void TestAHubInTheOldLayoutSaysSo() {
  NotesHubSession session;
  WriteFile(session.hub / "general" / "ideas.md", "idea\n");
  std::string error;
  const auto client = session.StartServer(remote::kNotesRootName, &error);
  Expect(client != nullptr && client->hello().named_root.has_value() && client->hello().named_root->old_layout,
         "a hub folder holding general/ is reported in the old layout: " + error);
  NotesHubSession projects;
  WriteFile(projects.hub / "projects" / "taskflow-16cda35a3934521a" / "plan.md", "plan\n");
  const auto other = projects.StartServer(remote::kNotesRootName, &error);
  Expect(other != nullptr && other->hello().named_root.has_value() && other->hello().named_root->old_layout,
         "and so is one holding projects/ of project keys: " + error);
}

void TestNamingThisMachineAsTheHubIsRefused() {
  NotesHubSession session;
  WriteFile(session.HubNote("plan.md"), "plan\n");
  std::string error;
  const auto client = session.StartServer(remote::kNotesRootName, &error);
  Expect(client != nullptr && client->hello().named_root.has_value(), "the hub answers: " + error);
  if (client == nullptr || !client->hello().named_root.has_value()) {
    return;
  }
  const remote::NamedRoot& hub = *client->hello().named_root;
  const std::optional<std::string> refusal =
      project::notes::HubRefusal(hub, "localhost", platform::MachineId(), session.hub);
  Expect(refusal.has_value() && refusal->find("This machine is the hub") != std::string::npos,
         "the same folder on the same machine is refused: " + refusal.value_or("accepted"));
  Expect(!project::notes::HubRefusal(hub, "localhost", platform::MachineId(), session.notes).has_value(),
         "another notes folder on this machine may link");
  Expect(!project::notes::HubRefusal(hub, "localhost", "0123456789abcdef0123456789abcdef", session.hub).has_value(),
         "the same path on another machine may link");
  remote::NamedRoot unknown = hub;
  unknown.machine_id.clear();
  Expect(!project::notes::HubRefusal(unknown, "localhost", "", session.hub).has_value(),
         "a host that reports no machine id is never taken for this one");
  Expect(!std::filesystem::exists(session.HubNote(".sync")) && ReadFile(session.HubNote("plan.md")) == "plan\n",
         "and asking wrote nothing in the folder");
}

void TestAHubInTheOldLayoutIsRefused() {
  NotesHubSession session;
  WriteFile(session.HubNote("general/ideas.md"), "idea\n");
  std::string error;
  const auto client = session.StartServer(remote::kNotesRootName, &error);
  Expect(client != nullptr && client->hello().named_root.has_value(), "the hub answers: " + error);
  if (client == nullptr || !client->hello().named_root.has_value()) {
    return;
  }
  const std::optional<std::string> refusal =
      project::notes::HubRefusal(*client->hello().named_root, "build-box", platform::MachineId(), session.notes);
  Expect(refusal == std::optional<std::string>(
                        "The notes on build-box are in the old layout. Start microide on build-box once, then sync again."),
         "the status says to start microide on the host once: " + refusal.value_or("accepted"));
  Expect(!std::filesystem::exists(session.notes) && !std::filesystem::exists(session.HubNote(".sync")) &&
             ReadFile(session.HubNote("general/ideas.md")) == "idea\n",
         "and nothing was written on either side");
}

void TestTheHubListsEveryRegularFileButItsSyncState() {
  NotesHubSession session;
  WriteFile(session.hub / "notes.md", "quick\n");
  WriteFile(session.hub / "Work" / "plan.md", "plan\n");
  for (const std::string_view name : kIgnoredFolderNames) {
    WriteFile(session.hub / std::string(name) / "kept.md", std::string(name) + "\n");
  }
  WriteFile(session.hub / ".gitignore", "*\n");
  WriteFile(session.hub / ".reminders" / "Work" / "plan.md", "reminder\n");
  WriteFile(session.hub / ".sync" / "local-state", "not a note\n");
  std::filesystem::create_symlink("notes.md", session.hub / "link.md");
  RequireGitCommandSuccess(session.hub, {"init", "-q"}, "the hub becomes a repository");
  session.Connect();
  const std::vector<std::string> paths = session.HubManifestPaths();
  Expect(Lists(paths, "notes.md") && Lists(paths, "Work/plan.md"), "notes are listed");
  for (const std::string_view name : kIgnoredFolderNames) {
    Expect(Lists(paths, std::string(name) + "/kept.md"), "a note under " + std::string(name) + " is listed");
  }
  Expect(Lists(paths, ".gitignore") && Lists(paths, ".reminders/Work/plan.md"),
         "hidden files other than the sync state are listed, and a .gitignore excludes nothing");
  Expect(Lists(paths, ".git/HEAD"), "a repository's folder is plain files: the hub is never listed through git");
  Expect(std::ranges::none_of(paths, [](const std::string& path) { return path.starts_with(".sync"); }),
         "the sync state is never listed");
  Expect(!Lists(paths, "link.md"), "a symlink is not followed");
}

void TestNothingUnderTheSyncFolderIsRecordedOrPushed() {
  NotesHubSession session;
  WriteFile(session.notes / "a.md", "a\n");
  WriteFile(session.notes / ".sync" / "stray", "local only\n");
  session.Connect();
  session.engine->LoadStore();
  session.Sync();
  Expect(ReadFile(session.hub / "a.md") == "a\n", "a note is pushed");
  Expect(!std::filesystem::exists(session.hub / ".sync"), "nothing under the sync folder reaches the hub");
  Expect(session.engine->StateOf(".sync/stray") == ContentState::Unknown, "and nothing there is recorded");
  Expect(std::filesystem::exists(session.notes / ".sync" / "stray"), "and the folder is left as it was");
}

void TestNotesInIgnoredFolderNamesSyncBothWays() {
  NotesHubSession session;
  for (const std::string_view name : kIgnoredFolderNames) {
    WriteFile(session.notes / std::string(name) / "here.md", "here\n");
    WriteFile(session.hub / std::string(name) / "there.md", "there\n");
  }
  WriteFile(session.hub / ".gitignore", "*\n");
  std::filesystem::create_directories(session.hub);
  RequireGitCommandSuccess(session.hub, {"init", "-q"}, "the hub becomes a repository");
  session.Connect();
  session.engine->LoadStore();
  session.Sync();
  session.Sync();
  for (const std::string_view name : kIgnoredFolderNames) {
    const std::string folder(name);
    Expect(ReadFile(session.hub / folder / "here.md") == "here\n", "a note under " + folder + " is pushed");
    Expect(ReadFile(session.notes / folder / "here.md") == "here\n", "and stays here after the next sync");
    Expect(ReadFile(session.notes / folder / "there.md") == "there\n", "a hub note under " + folder + " is pulled");
  }
  Expect(ReadFile(session.notes / ".gitignore") == "*\n" && std::filesystem::exists(session.notes / ".git" / "HEAD"),
         "the hub's .gitignore and .git folder arrive as plain files");
}

void TestProgramsOnTheHubReachALinkedMachine() {
  NotesHubSession session;
  WriteFile(session.hub / "Work" / "plan.md", "plan\n");
  WriteFile(session.hub / "Work" / "old.md", "old\n");
  WriteFile(session.hub / "gone.md", "gone\n");
  session.Connect();
  session.engine->LoadStore();
  if (!session.Watch()) {
    return;
  }
  session.Sync();
  Expect(Holds(session.notes / "Work" / "plan.md", "plan\n") && Holds(session.notes / "gone.md", "gone\n"),
         "the first sync pulls the hub's notes");
  WriteFile(session.hub / "Briefings" / "2026-12-18.md", "briefing\n");
  WriteFile(session.hub / "Work" / "plan.md", "plan, rewritten on the host\n");
  std::filesystem::rename(session.hub / "Work" / "old.md", session.hub / "Work" / "renamed.md");
  std::filesystem::remove(session.hub / "gone.md");
  const bool followed = WaitFor(
      [&] {
        session.engine->Flush();
        return Holds(session.notes / "Briefings" / "2026-12-18.md", "briefing\n") &&
               Holds(session.notes / "Work" / "plan.md", "plan, rewritten on the host\n") &&
               Holds(session.notes / "Work" / "renamed.md", "old\n") &&
               !std::filesystem::exists(session.notes / "Work" / "old.md") &&
               !std::filesystem::exists(session.notes / "gone.md");
      },
      std::chrono::seconds(10));
  Expect(followed, "a write, a rewrite, a rename and a removal by a program on the host reach the machine "
                   "with no sync requested");
}

}

void RegisterNotesHubTests(std::vector<TestCase>& tests) {
  AddTest(tests, "NotesHub/TheNamedRootIsTheHostsOwnNotesFolder", TestTheNamedRootIsTheHostsOwnNotesFolder);
  AddTest(tests, "NotesHub/AnUnknownNamedRootIsRefused", TestAnUnknownNamedRootIsRefused);
  AddTest(tests, "NotesHub/AHubInTheOldLayoutSaysSo", TestAHubInTheOldLayoutSaysSo);
  AddTest(tests, "NotesHub/NamingThisMachineAsTheHubIsRefused", TestNamingThisMachineAsTheHubIsRefused);
  AddTest(tests, "NotesHub/AHubInTheOldLayoutIsRefused", TestAHubInTheOldLayoutIsRefused);
  AddTest(tests, "NotesHub/TheHubListsEveryRegularFileButItsSyncState",
          TestTheHubListsEveryRegularFileButItsSyncState);
  AddTest(tests, "NotesHub/NothingUnderTheSyncFolderIsRecordedOrPushed",
          TestNothingUnderTheSyncFolderIsRecordedOrPushed);
  AddTest(tests, "NotesHub/NotesInIgnoredFolderNamesSyncBothWays", TestNotesInIgnoredFolderNamesSyncBothWays);
  AddTest(tests, "NotesHub/ProgramsOnTheHubReachALinkedMachine", TestProgramsOnTheHubReachALinkedMachine);
}

}
