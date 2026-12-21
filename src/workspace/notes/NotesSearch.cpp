#include "workspace/notes/NotesSearch.h"

#include <algorithm>
#include <map>
#include <unordered_map>
#include <utility>

#include "util/InvokeIfSet.h"
#include "util/StringUtil.h"
#include "workspace/notes/NotesPlaceText.h"
#include "workspace/notes/NotesWork.h"

namespace microide::workspace {

namespace notes = project::notes;

namespace {

constexpr std::size_t kRecentNotesListed = 100;

}

struct NotesSearch::SearchInputs {
  std::string query;
  bool recent = false;
  std::uint64_t generation = 0;
  std::shared_ptr<const std::atomic<std::uint64_t>> current;
  std::filesystem::path root;
  std::vector<OpenNoteSnapshot> open_notes;
  std::function<std::vector<notes::TreeNote>(const std::filesystem::path&, const std::function<bool()>&)> list_tree;
  std::function<bool(const std::filesystem::path&, std::string&)> read_note;
};

NotesSearch::NotesSearch(project::FileReadService& reads, project::FileWriteService& writes,
                         const NotesFolderListings& listings, Inputs inputs)
    : reads_(reads), writes_(writes), listings_(listings), inputs_(std::move(inputs)) {}

NotesSearch::~NotesSearch() {
  ++*filter_.current;
  ++*finder_.current;
}

std::set<std::string, std::less<>> NotesSearch::ListedFolders() const {
  std::set<std::string, std::less<>> listed;
  std::vector<std::string> pending{std::string()};
  while (!pending.empty()) {
    const std::string folder = std::move(pending.back());
    pending.pop_back();
    const NotesFolderListings::FolderListing* listing = listings_.Listing(folder);
    if (listing == nullptr || !inputs_.expanded(folder)) {
      continue;
    }
    for (const notes::FolderEntry& child : listing->folders) {
      std::string child_folder = notes::ChildFolder(folder, child.name);
      listed.insert(child_folder);
      pending.push_back(std::move(child_folder));
    }
  }
  return listed;
}

std::vector<NotesSearch::Match> NotesSearch::ProvisionalMatches() const {
  std::vector<Match> matches;
  const auto contains = [this](std::string_view text) {
    return util::FindCaseInsensitiveAscii(text, filter_.query) != std::string_view::npos;
  };
  const auto listed = [&matches](std::string_view folder, std::string_view name) {
    return std::ranges::any_of(matches,
                               [&](const Match& match) { return match.folder == folder && match.name == name; });
  };
  for (const Match& previous : filter_.results) {
    if (contains(previous.name)) {
      matches.push_back(Match{.folder = previous.folder, .name = previous.name, .modified = previous.modified});
    } else if (previous.line.has_value() && contains(*previous.line)) {
      matches.push_back(previous);
    }
  }
  listings_.ForEachLoaded([&](const std::string& folder, const NotesFolderListings::FolderListing& listing) {
    for (const notes::NoteEntry& note : listing.notes) {
      if (contains(note.name) && !listed(folder, note.name)) {
        matches.push_back(Match{.folder = folder, .name = note.name, .modified = note.modified});
      }
    }
  });
  return matches;
}

std::vector<NotesSearch::TreeEntry> NotesSearch::OrderAsTree(const std::vector<Match>& matches,
                                                             const std::set<std::string, std::less<>>& kept_folders) {
  std::set<std::string, std::less<>> folders;
  const auto add_with_ancestors = [&folders](std::string folder) {
    while (!folder.empty() && folders.insert(folder).second) {
      folder = notes::ParentFolder(folder);
    }
  };
  for (const std::string& folder : kept_folders) {
    add_with_ancestors(folder);
  }
  std::map<std::string, std::vector<const Match*>, std::less<>> notes_in;
  for (const Match& match : matches) {
    add_with_ancestors(match.folder);
    notes_in[match.folder].push_back(&match);
  }
  std::map<std::string, std::vector<notes::FolderEntry>, std::less<>> children;
  for (const std::string& folder : folders) {
    children[notes::ParentFolder(folder)].push_back(notes::FolderEntry{.name = std::string(notes::FolderName(folder))});
  }
  std::vector<TreeEntry> ordered;
  const std::function<void(const std::string&, int)> emit = [&](const std::string& folder, int depth) {
    if (auto child_list = children.find(folder); child_list != children.end()) {
      notes::SortFoldersByName(child_list->second);
      for (const notes::FolderEntry& child : child_list->second) {
        std::string child_folder = notes::ChildFolder(folder, child.name);
        ordered.push_back(TreeEntry{.folder = true, .path = child_folder, .depth = depth});
        emit(child_folder, depth + 1);
      }
    }
    if (auto listed = notes_in.find(folder); listed != notes_in.end()) {
      std::ranges::sort(listed->second, [](const Match* a, const Match* b) {
        return a->modified != b->modified ? a->modified > b->modified : a->name < b->name;
      });
      for (const Match* match : listed->second) {
        ordered.push_back(TreeEntry{.folder = false, .path = folder, .match = match, .depth = depth});
      }
    }
  };
  emit({}, 0);
  return ordered;
}

NotesSearch::FilterTree NotesSearch::TakeFilterTree() {
  FilterTree tree;
  if (!filter_.complete) {
    tree.provisional = ProvisionalMatches();
  }
  const std::vector<Match>& matches = filter_.complete ? filter_.results : tree.provisional;
  const std::set<std::string, std::less<>> kept =
      filter_.complete ? std::set<std::string, std::less<>>{} : filter_listed_folders_;
  tree.entries = OrderAsTree(matches, kept);
  std::set<std::string, std::less<>> listed_folders;
  for (const TreeEntry& entry : tree.entries) {
    if (entry.folder) {
      listed_folders.insert(entry.path);
    }
  }
  filter_listed_folders_ = std::move(listed_folders);
  return tree;
}

void NotesSearch::SetFilter(std::string query) {
  if (query == filter_.query) {
    return;
  }
  if (filter_.query.empty()) {
    filter_listed_folders_ = ListedFolders();
  }
  filter_.query = std::move(query);
  if (filter_.query.empty()) {
    filter_.results.clear();
    filter_listed_folders_.clear();
  }
  Start(filter_);
  util::InvokeIfSet(inputs_.changed);
}

void NotesSearch::Find(std::string query, std::function<void(std::vector<NoteMatch>)> deliver) {
  finder_.query = std::move(query);
  finder_.recent = finder_.query.empty();
  finder_deliver_ = std::move(deliver);
  Start(finder_);
  BeginGuardedNotesWork(writes_, alive_, [this] { return std::function<void()>([this] { DeliverFoundNotes(); }); });
}

std::vector<NoteMatch> NotesSearch::FoundNotes() const {
  const std::filesystem::path root = notes::NotesRoot();
  std::vector<NoteMatch> found;
  const auto add = [&](const Match& match) {
    found.push_back(NoteMatch{.path = notes::NotePath(notes::FolderPath(root, match.folder), match.name),
                              .name = match.name,
                              .place = NotesFolderDisplay(match.folder),
                              .line = match.line.value_or(std::string())});
  };
  if (finder_.recent) {
    for (const Match& match : finder_.results) {
      add(match);
    }
    return found;
  }
  for (const TreeEntry& entry : OrderAsTree(finder_.results, {})) {
    if (!entry.folder) {
      add(*entry.match);
    }
  }
  return found;
}

void NotesSearch::DeliverFoundNotes() {
  if (!finder_deliver_ || !finder_.complete) {
    return;
  }
  const std::function<void(std::vector<NoteMatch>)> deliver = std::exchange(finder_deliver_, {});
  deliver(FoundNotes());
}

void NotesSearch::Restart() {
  if (!filter_.query.empty()) {
    Start(filter_);
  }
  if (finder_deliver_) {
    Start(finder_);
  }
}

void NotesSearch::Start(Search& search) {
  const std::uint64_t generation = ++*search.current;
  search.complete = true;
  if (!inputs_.has_project() || (search.query.empty() && !search.recent)) {
    search.results.clear();
    return;
  }
  search.complete = false;
  auto inputs = std::make_shared<SearchInputs>(SearchInputs{
      .query = search.query,
      .recent = search.recent && search.query.empty(),
      .generation = generation,
      .current = search.current,
      .root = notes::NotesRoot(),
      .open_notes = inputs_.open_note_texts && !search.query.empty()
                        ? inputs_.open_note_texts([](const std::filesystem::path& note) {
                            return notes::IsNote(note);
                          })
                        : std::vector<OpenNoteSnapshot>{},
      .list_tree = inputs_.list_note_tree,
      .read_note = inputs_.read_note,
  });
  auto results = std::make_shared<std::vector<Match>>();
  (void)reads_.Begin({
      .on_worker = [inputs, results](std::string&) { *results = Run(*inputs); },
      .on_complete =
          [this, &search, alive = std::weak_ptr<int>(alive_), generation,
           results](project::FileReadService::Completion done) {
            if (alive.lock() == nullptr || done.status == project::FileReadService::Status::Cancelled ||
                search.current->load() != generation) {
              return;
            }
            Apply(search, std::move(*results));
          },
      .read_path = false,
  });
}

std::vector<NotesSearch::Match> NotesSearch::Run(const SearchInputs& inputs) {
  const auto stale = [&inputs] { return inputs.current->load() != inputs.generation; };
  std::vector<notes::TreeNote> tree =
      inputs.list_tree && !inputs.root.empty() ? inputs.list_tree(inputs.root, stale) : std::vector<notes::TreeNote>{};
  std::vector<Match> results;
  if (stale()) {
    return results;
  }
  if (inputs.recent) {
    std::ranges::sort(tree, [](const notes::TreeNote& a, const notes::TreeNote& b) {
      return a.modified != b.modified ? a.modified > b.modified : a.name < b.name;
    });
    if (tree.size() > kRecentNotesListed) {
      tree.resize(kRecentNotesListed);
    }
    for (notes::TreeNote& note : tree) {
      results.push_back(Match{.folder = std::move(note.folder), .name = std::move(note.name), .modified = note.modified});
    }
    return results;
  }
  std::unordered_map<std::string, const OpenNoteSnapshot*> open;
  for (const OpenNoteSnapshot& note : inputs.open_notes) {
    open.emplace(note.path.lexically_normal().string(), &note);
  }
  std::string text;
  const auto line_of = [&](const std::filesystem::path& note) -> std::optional<std::string> {
    if (const auto it = open.find(note.lexically_normal().string()); it != open.end()) {
      text = it->second->serialize();
    } else if (!inputs.read_note || !inputs.read_note(note, text)) {
      return std::nullopt;
    }
    return notes::FirstMatchingLine(text, inputs.query);
  };
  for (notes::TreeNote& note : tree) {
    if (stale()) {
      return {};
    }
    std::optional<std::string> line = line_of(notes::NotePath(notes::FolderPath(inputs.root, note.folder), note.name));
    if (line.has_value() || util::FindCaseInsensitiveAscii(note.name, inputs.query) != std::string_view::npos) {
      results.push_back(Match{.folder = std::move(note.folder),
                              .name = std::move(note.name),
                              .modified = note.modified,
                              .line = std::move(line)});
    }
  }
  return results;
}

void NotesSearch::Apply(Search& search, std::vector<Match> results) {
  search.results = std::move(results);
  search.complete = true;
  if (&search == &finder_) {
    DeliverFoundNotes();
  } else {
    util::InvokeIfSet(inputs_.changed);
  }
}

}
