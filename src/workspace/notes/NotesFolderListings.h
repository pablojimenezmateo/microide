#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "project/FileWriteService.h"
#include "project/NotesLibrary.h"

namespace microide::workspace {

class NotesFolderListings {
 public:
  using FolderListing = project::notes::FolderListing;

  struct Inputs {
    std::function<FolderListing(const std::filesystem::path& folder_path)> list_folder;
    std::function<bool()> has_project;
    std::function<bool(std::string_view folder)> expanded;
    std::function<bool()> sync_works;
    std::function<void()> sync_rescan;
    std::function<void()> changed;
    std::function<void()> rescanned;
  };

  NotesFolderListings(project::FileWriteService& writes, Inputs inputs);
  ~NotesFolderListings();
  NotesFolderListings(const NotesFolderListings&) = delete;
  NotesFolderListings& operator=(const NotesFolderListings&) = delete;

  void Ensure();
  void MarkStale();
  void SetShowing(bool showing);
  void WindowFocusGained();
  void WatchAgainIfPolling();
  [[nodiscard]] bool WatchesNatively() const { return watches_natively_; }
  [[nodiscard]] std::vector<std::filesystem::path> WatchedFolders() const;
  [[nodiscard]] const FolderListing* Listing(std::string_view folder) const;
  [[nodiscard]] FolderListing* Edit(std::string_view folder);
  void ForEachLoaded(const std::function<void(const std::string& folder, const FolderListing& listing)>& visit) const;

  void RecordCreatedNote(const std::string& folder, std::string name);
  void RecordCreatedFolder(const std::string& parent, std::string name);
  void Forget(std::string_view folder);
  void ReplaceFolderPrefix(std::string_view from, std::string_view to);

 private:
  struct FolderState {
    FolderListing listing;
    std::uint64_t generation = 0;
    bool loaded = false;
    bool stale = false;
    bool loading = false;
  };
  struct Watch;

  void Load(const std::string& folder);
  void ArmWatch();
  void ArmWatchIfChanged();
  [[nodiscard]] std::vector<std::filesystem::path> FoldersToWatch() const;
  void Rescan();

  project::FileWriteService& writes_;
  Inputs inputs_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::map<std::string, FolderState, std::less<>> folders_;
  std::uint64_t generation_ = 0;
  std::vector<std::filesystem::path> armed_folders_;
  bool showing_ = false;
  bool owed_ = false;
  bool watches_natively_ = false;
  std::shared_ptr<Watch> watch_;
};

}
