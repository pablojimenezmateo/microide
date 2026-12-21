#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "project/FileReadService.h"
#include "project/FileWriteService.h"
#include "project/NotesLibrary.h"
#include "workspace/notes/NotesFolderListings.h"

namespace microide::workspace {

struct OpenNoteSnapshot {
  std::filesystem::path path;
  std::function<std::string()> serialize;
};

struct NoteMatch {
  std::filesystem::path path;
  std::string name;
  std::string place;
  std::string line;
};

class NotesSearch {
 public:
  struct Inputs {
    std::function<bool()> has_project;
    std::function<bool(std::string_view folder)> expanded;
    std::function<std::vector<OpenNoteSnapshot>(const std::function<bool(const std::filesystem::path& note)>& wanted)>
        open_note_texts;
    std::function<std::vector<project::notes::TreeNote>(const std::filesystem::path& notes_root,
                                                        const std::function<bool()>& stop)>
        list_note_tree;
    std::function<bool(const std::filesystem::path& note, std::string& text)> read_note;
    std::function<void()> changed;
  };

  struct Match {
    std::string folder;
    std::string name;
    std::filesystem::file_time_type modified;
    std::optional<std::string> line;
  };
  struct TreeEntry {
    bool folder = false;
    std::string path;
    const Match* match = nullptr;
    int depth = 0;
  };
  struct FilterTree {
    std::vector<Match> provisional;
    std::vector<TreeEntry> entries;
  };

  NotesSearch(project::FileReadService& reads, project::FileWriteService& writes,
              const NotesFolderListings& listings, Inputs inputs);
  ~NotesSearch();
  NotesSearch(const NotesSearch&) = delete;
  NotesSearch& operator=(const NotesSearch&) = delete;

  void SetFilter(std::string query);
  [[nodiscard]] const std::string& Filter() const { return filter_.query; }
  void Find(std::string query, std::function<void(std::vector<NoteMatch>)> deliver);
  void Restart();
  [[nodiscard]] FilterTree TakeFilterTree();

 private:
  struct Search {
    std::string query;
    std::shared_ptr<std::atomic<std::uint64_t>> current = std::make_shared<std::atomic<std::uint64_t>>(0);
    bool complete = true;
    bool recent = false;
    std::vector<Match> results;
  };
  struct SearchInputs;

  void Start(Search& search);
  [[nodiscard]] static std::vector<Match> Run(const SearchInputs& inputs);
  void Apply(Search& search, std::vector<Match> results);
  [[nodiscard]] std::vector<Match> ProvisionalMatches() const;
  [[nodiscard]] std::set<std::string, std::less<>> ListedFolders() const;
  [[nodiscard]] static std::vector<TreeEntry> OrderAsTree(const std::vector<Match>& matches,
                                                          const std::set<std::string, std::less<>>& kept_folders);
  [[nodiscard]] std::vector<NoteMatch> FoundNotes() const;
  void DeliverFoundNotes();

  project::FileReadService& reads_;
  project::FileWriteService& writes_;
  const NotesFolderListings& listings_;
  Inputs inputs_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  Search filter_;
  Search finder_;
  std::set<std::string, std::less<>> filter_listed_folders_;
  std::function<void(std::vector<NoteMatch>)> finder_deliver_;
};

}
