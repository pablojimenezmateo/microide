#include "TestSupport.h"

#include "compare/MergeModel.h"
#include "editor/TextLayout.h"
#include "workspace/git/MergeResolverContext.h"
#include "workspace/state/WorkspaceTabState.h"

#include <span>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using microide::compare::BuildMergeModel;
using microide::compare::BootstrapMergeResultText;
using microide::compare::MergeChoice;
using microide::compare::MergeChoiceLines;
using microide::compare::MergeModel;
using microide::compare::MergeResultText;

std::vector<std::string> MergeResultLines(const MergeModel& model) {
  const std::string text = MergeResultText(model, "\n");
  std::vector<std::string> lines;
  std::size_t start = 0;
  for (std::size_t end = text.find('\n'); end != std::string::npos; end = text.find('\n', start)) {
    lines.emplace_back(text, start, end - start);
    start = end + 1;
  }
  lines.emplace_back(text, start);
  return lines;
}

void TestSidesThatDisagreeOnTheFinalNewlineMergeWithoutABlankLine() {
  const auto both = [](const std::string& base, const std::string& incoming, const std::string& current,
                       MergeChoice choice) {
    auto model = BuildMergeModel(base, incoming, current);
    for (auto& hunk : model.hunks) {
      if (hunk.conflict) {
        hunk.choice = choice;
      }
    }
    return MergeResultText(model);
  };
  Expect(both("a", "a\nb\n", "a\nc\n", MergeChoice::BothIncomingFirst) == "a\nb\nc\n",
         "both sides append to a base without a final newline: " +
             both("a", "a\nb\n", "a\nc\n", MergeChoice::BothIncomingFirst));
  Expect(both("a\n", "a\nb", "a\nc\n", MergeChoice::BothCurrentFirst) == "a\nc\nb",
         "one side dropped the final newline, and it stays dropped: " +
             both("a\n", "a\nb", "a\nc\n", MergeChoice::BothCurrentFirst));
  Expect(both("", "b\n", "c", MergeChoice::BothIncomingFirst) == "b\nc",
         "two first lines of an empty text: " + both("", "b\n", "c", MergeChoice::BothIncomingFirst));
  for (const MergeChoice side : {MergeChoice::Base, MergeChoice::Incoming, MergeChoice::Current}) {
    auto model = BuildMergeModel("a", "a\nb\n", "a\nc");
    for (auto& hunk : model.hunks) {
      hunk.choice = side;
    }
    const std::string expected = side == MergeChoice::Base ? "a" : side == MergeChoice::Incoming ? "a\nb\n" : "a\nc";
    Expect(MergeResultText(model) == expected, "one side taken everywhere is that side's text: " + MergeResultText(model));
  }
  Expect(MergeResultText(BuildMergeModel("a\nb\n", "a\nb", "A\nb\n")) == "A\nb",
         "a final newline one side removed stays removed beside the other side's edit: " +
             MergeResultText(BuildMergeModel("a\nb\n", "a\nb", "A\nb\n")));
  Expect(MergeResultText(BuildMergeModel("a\nb", "a\nb\n", "A\nb")) == "A\nb\n",
         "a final newline one side added stays beside the other side's edit: " +
             MergeResultText(BuildMergeModel("a\nb", "a\nb\n", "A\nb")));
}

void TestMergeSharedDeletionResolves() {
  auto model = BuildMergeModel("a\nb\nc\n", "a\nc\n", "a\nc\n");
  const auto result = MergeResultLines(model);
  Expect(result.size() == 3, "both-sides deletion resolves to a\\nc\\n plus trailing empty");
  Expect(result[0] == "a" && result[1] == "c", "the shared deletion is applied");
}

void TestMergeSingleSidedChange() {
  auto model = BuildMergeModel("alpha\nbeta\ngamma\n", "alpha\nbeta-incoming\ngamma\n",
                               "alpha\nbeta\ngamma\n");
  Expect(model.hunks.size() == 1, "single-sided merge should produce one hunk");
  Expect(!model.hunks.front().conflict, "single-sided merge should not conflict");
  Expect(model.hunks.front().choice == MergeChoice::Incoming,
         "single-sided merge should bootstrap to the changed side");

  const auto result = MergeResultLines(model);
  Expect(result.size() == 4, "single-sided merge should preserve trailing empty line");
  Expect(result[1] == "beta-incoming", "single-sided merge should use incoming change");
}

void TestMergeIndependentChanges() {
  const auto model = BuildMergeModel("one\ntwo\nthree\nfour\n", "one\ntwo-incoming\nthree\nfour\n",
                                     "one\ntwo\nthree\nfour-current\n");
  Expect(model.hunks.size() == 2, "independent changes should stay as separate hunks");
  Expect(!model.hunks[0].conflict && !model.hunks[1].conflict,
         "independent changes should not conflict");

  const auto result = MergeResultLines(model);
  Expect(result[1] == "two-incoming", "merge should keep incoming-only change");
  Expect(result[3] == "four-current", "merge should keep current-only change");
}

void TestMergeFarApartEditsInARepetitiveFileDoNotConflict() {
  constexpr int kRecords = 700;
  constexpr int kMiddle = kRecords / 2;
  std::string base;
  std::string incoming;
  std::string current;
  for (int record = 0; record < kRecords; ++record) {
    for (const std::string_view line : {"  {", "    \"value\": 1", "  },"}) {
      const bool value = line.starts_with("    ");
      base.append(line).append("\n");
      incoming.append(value && (record == 3 || record == kRecords - 4) ? std::string_view("    \"value\": 2") : line)
          .append("\n");
      current.append(value && record == kMiddle ? std::string_view("    \"value\": 3") : line).append("\n");
    }
  }
  const auto model = BuildMergeModel(base, incoming, current);
  std::size_t conflicts = 0;
  for (const auto& hunk : model.hunks) {
    conflicts += hunk.conflict ? 1 : 0;
  }
  Expect(model.hunks.size() == 3 && conflicts == 0,
         "two far-apart edits on one side and one between them on the other merge cleanly in a file with no "
         "unique line: hunks=" + std::to_string(model.hunks.size()) + " conflicts=" + std::to_string(conflicts));
  const auto result = MergeResultLines(model);
  const auto value_of = [&result](int record) {
    const auto line = static_cast<std::size_t>(record * 3 + 1);
    return line < result.size() ? result[line] : std::string();
  };
  Expect(result.size() == static_cast<std::size_t>(kRecords * 3 + 1) && value_of(3) == "    \"value\": 2" &&
             value_of(kMiddle) == "    \"value\": 3" && value_of(kRecords - 4) == "    \"value\": 2",
         "the merge keeps all three edits");
}

void TestMergeConflictChoiceHandling() {
  auto model = BuildMergeModel("keep\nbase-line\n", "keep\nincoming-line\n",
                               "keep\ncurrent-line\n");
  Expect(model.hunks.size() == 1, "overlapping edits should produce one hunk");
  Expect(model.hunks.front().conflict, "overlapping edits should conflict");

  const auto base_result = MergeResultLines(model);
  Expect(base_result[1] == "base-line", "conflict should default to base content");

  model.hunks.front().choice = MergeChoice::Incoming;
  const auto incoming_result = MergeResultLines(model);
  Expect(incoming_result[1] == "incoming-line", "incoming choice should update merge result");

  model.hunks.front().choice = MergeChoice::Current;
  const auto current_result = MergeResultLines(model);
  Expect(current_result[1] == "current-line", "current choice should update merge result");
}

void TestMergeIdenticalInsertions() {
  const auto model =
      BuildMergeModel("top\nbottom\n", "top\nshared\nbottom\n", "top\nshared\nbottom\n");
  Expect(model.hunks.size() == 1, "matching insertions should still form one hunk");
  Expect(!model.hunks.front().conflict, "matching insertions should auto-resolve");

  const auto result = MergeResultLines(model);
  Expect(result[1] == "shared", "matching insertions should appear once in the merge result");
}

void TestMergeBothChoiceConcatenatesConflictInsertions() {
  auto model = BuildMergeModel("top\nbottom\n", "top\nincoming\nbottom\n",
                               "top\ncurrent\nbottom\n");
  Expect(model.hunks.size() == 1, "conflicting insertions should produce one hunk");
  Expect(model.hunks.front().conflict,
         "different insertions at the same position should conflict");

  model.hunks.front().choice = MergeChoice::Both;
  const auto lines = MergeChoiceLines(model.hunks.front(), model.hunks.front().choice);
  Expect(lines.size() == 2, "both choice should keep both insertion blocks");
  Expect(lines[0] == "current", "both choice should keep current lines first");
  Expect(lines[1] == "incoming", "both choice should append incoming lines");
  const auto incoming_first =
      MergeChoiceLines(model.hunks.front(), MergeChoice::BothIncomingFirst);
  Expect(incoming_first.size() == 2 && incoming_first[0] == "incoming" &&
             incoming_first[1] == "current",
         "the explicit incoming-first variant still orders incoming first");
}

void TestMergeTouchingChangesAreOneConflict() {
  const auto model = BuildMergeModel("alpha\nbeta\ngamma\n", "alpha\ninserted\nbeta\ngamma\n",
                                     "alpha\nbeta-current\ngamma\n");
  Expect(model.hunks.size() == 1,
         "an insertion at a replacement's boundary joins the replacement's hunk");
  Expect(model.hunks[0].conflict, "the joined hunk is a conflict, as in git");
  Expect(model.hunks[0].base_start == 1 && model.hunks[0].base_end == 2,
         "the hunk spans the replaced base line");

  const auto after = BuildMergeModel("alpha\nbeta\ngamma\n", "alpha\nbeta\ninserted\ngamma\n",
                                     "alpha\nbeta-current\ngamma\n");
  Expect(after.hunks.size() == 1 && after.hunks[0].conflict,
         "an insertion right after the replacement is the same conflict");

  const auto apart = BuildMergeModel("alpha\nbeta\nmid\ngamma\n",
                                     "alpha\nbeta\nmid\ninserted\ngamma\n",
                                     "alpha\nbeta-current\nmid\ngamma\n");
  Expect(apart.hunks.size() == 2 && !apart.hunks[0].conflict && !apart.hunks[1].conflict,
         "with an unchanged line between them the two changes merge cleanly");
  Expect(BootstrapMergeResultText(apart) == "alpha\nbeta-current\nmid\ninserted\ngamma\n",
         "and the clean merge is git's");

  const auto twice = BuildMergeModel("a\n\n\n", "a\n\n", "a\n\n");
  Expect(BootstrapMergeResultText(twice) == "a\n\n", "the same deletion on both sides applies once");
}

void TestMergeRandomTriplesAgreeWithGitMergeFile() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path dir = temp_dir.path();
  std::uint64_t state = 0x2545F4914F6CDD1Dull;
  const auto next = [&state](std::uint64_t bound) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return bound == 0 ? 0 : static_cast<std::size_t>(state % bound);
  };
  const auto edit = [&](std::vector<std::string> lines, const char* tag) {
    const std::size_t edits = 1 + next(3);
    for (std::size_t e = 0; e < edits; ++e) {
      const std::string fresh = std::string(tag) + std::to_string(e);
      const std::size_t kind = next(3);
      if (kind == 0 && !lines.empty()) {
        lines[next(lines.size())] = fresh;
      } else if (kind == 1 || lines.empty()) {
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(next(lines.size() + 1)), fresh);
      } else {
        lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(next(lines.size())));
      }
    }
    return lines;
  };
  const auto join = [](const std::vector<std::string>& lines) {
    std::string text;
    for (const std::string& line : lines) {
      text += line;
      text += '\n';
    }
    return text;
  };
  int agreed_clean = 0;
  int agreed_conflict = 0;
  for (int trial = 0; trial < 120; ++trial) {
    std::vector<std::string> base;
    const std::size_t count = 2 + next(9);
    for (std::size_t i = 0; i < count; ++i) {
      base.push_back("b" + std::to_string(i));
    }
    const std::string base_text = join(base);
    const std::string current_text = join(edit(base, "c"));
    const std::string incoming_text = join(edit(base, "i"));
    WriteFile(dir / "base", base_text);
    WriteFile(dir / "current", current_text);
    WriteFile(dir / "incoming", incoming_text);
    const int git_exit = RunCommand("cd '" + dir.string() +
                                    "' && git merge-file -p current base incoming > merged 2>/dev/null");
    const bool git_conflict = git_exit != 0;
    const std::string git_text = ReadFile(dir / "merged");

    const auto model = BuildMergeModel(base_text, incoming_text, current_text);
    bool conflict = false;
    for (const auto& hunk : model.hunks) {
      conflict = conflict || hunk.conflict;
    }
    const std::string label = "trial " + std::to_string(trial) + " base=[" + base_text +
                              "] current=[" + current_text + "] incoming=[" + incoming_text + "]";
    Expect(conflict == git_conflict,
           ("the model conflicts exactly where git merge-file does: " + label).c_str());
    if (!conflict && !git_conflict) {
      Expect(BootstrapMergeResultText(model) == git_text,
             ("a clean merge produces git's text: " + label + " git=[" + git_text + "] model=[" +
              BootstrapMergeResultText(model) + "]")
                 .c_str());
      ++agreed_clean;
    } else if (conflict && git_conflict) {
      ++agreed_conflict;
    }
  }
  Expect(agreed_clean >= 20 && agreed_conflict >= 20,
         "the generator produced both clean and conflicting merges");
}

void TestMergeChoiceLabels() {
  Expect(std::string_view(microide::compare::MergeChoiceLabel(MergeChoice::Incoming)) ==
             "incoming",
         "incoming merge choice label should match");
  Expect(std::string_view(microide::compare::MergeChoiceLabel(MergeChoice::Current)) ==
             "current",
         "current merge choice label should match");
  Expect(std::string_view(microide::compare::MergeChoiceLabel(MergeChoice::Base)) == "base",
         "base merge choice label should match");
  Expect(std::string_view(microide::compare::MergeChoiceLabel(MergeChoice::Both)) == "both",
         "both merge choice label should match");
}

void TestMergeChoiceLabelsRoundTrip() {
  for (const MergeChoice choice :
       {MergeChoice::Base, MergeChoice::Incoming, MergeChoice::Current, MergeChoice::Both,
        MergeChoice::BothCurrentFirst, MergeChoice::BothIncomingFirst}) {
    Expect(microide::compare::ParseMergeChoice(microide::compare::MergeChoiceLabel(choice)) ==
               choice,
           std::string("merge choice label should round-trip: ") +
               microide::compare::MergeChoiceLabel(choice));
  }
  Expect(microide::compare::ParseMergeChoice("garbage") == MergeChoice::Base,
         "an unknown merge choice label reads as base");
}

void TestBootstrapMergeResultTextUsesOneTimeChoices() {
  const auto model = BuildMergeModel("zero\nsame\nmid\nlast\n", "zero\nincoming\nmid\nlast\n",
                                     "zero\nsame\nmid\ncurrent\n");
  Expect(BootstrapMergeResultText(model) == "zero\nincoming\nmid\ncurrent\n",
         "bootstrap merge result should apply only the initial per-hunk choices");
}

void TestMergeModelLinesSurviveCopyAndMove() {
  const std::string short_base = "a\nb\n";
  const std::string long_incoming =
      "a\n" + std::string(200, 'x') + "\nb\n";
  const std::string long_current = "a\n" + std::string(200, 'y') + "\nb\n";

  const auto check = [](const MergeModel& model, std::string_view what) {
    Expect(model.base_lines.size() >= 2, std::string(what) + ": base lines survived");
    Expect(model.base_lines[0] == "a", std::string(what) + ": base line 0 still reads 'a'");
    Expect(model.incoming_lines.size() >= 2, std::string(what) + ": incoming lines survived");
    Expect(model.incoming_lines[1] == std::string(200, 'x'),
           std::string(what) + ": the long incoming line still reads its own bytes");
    Expect(model.current_lines[1] == std::string(200, 'y'),
           std::string(what) + ": the long current line still reads its own bytes");
    for (const auto& hunk : model.hunks) {
      for (std::string_view line : hunk.incoming_lines) {
        Expect(line.find('\0') == std::string_view::npos,
               std::string(what) + ": a hunk's line view must not read freed memory");
      }
    }
  };

  MergeModel built = BuildMergeModel(short_base, long_incoming, long_current);
  check(built, "as built");

  const MergeModel moved = std::move(built);
  check(moved, "after move");

  const MergeModel copied = moved;
  check(copied, "after copy");

  {
    MergeModel scoped = BuildMergeModel(short_base, long_incoming, long_current);
    const MergeModel survivor = std::move(scoped);
    scoped = MergeModel{};
    check(survivor, "after the source model was reset");
  }

  Expect(MergeResultText(copied) == MergeResultText(moved),
         "a copied model must produce the same result text as its source");
}

void TestMergeResultTextHonorsRequestedLineEnding() {
  auto model = BuildMergeModel("alpha\r\nbeta\r\n", "alpha\r\nbeta-incoming\r\n",
                               "alpha\r\nbeta\r\n");
  model.hunks.front().choice = MergeChoice::Incoming;
  Expect(MergeResultText(model, "\r\n") == "alpha\r\nbeta-incoming\r\n",
         "merge result text should preserve the caller-selected line ending");
}

void TestMergeLargeInputsUseSharedFallbackDiff() {
  std::string base;
  std::string incoming;
  std::string current;
  for (int line = 0; line < 900; ++line) {
    const std::string text = "line " + std::to_string(line) + "\n";
    base += text;
    incoming += line == 450 ? "line 450 incoming\n" : text;
    current += line == 452 ? "line 452 current\n" : text;
  }

  const auto model = BuildMergeModel(base, incoming, current);
  Expect(model.hunks.size() == 2,
         "large merge inputs should still produce independent hunks without exhausting memory");
  const auto result = MergeResultLines(model);
  Expect(result[450] == "line 450 incoming" && result[452] == "line 452 current",
         "large merge inputs should keep both sides' independent edits");
}

}

void TestEnsureMergePreviewLinesCachesByKey() {
  using microide::workspace::EnsureMergePreviewLines;
  using microide::workspace::MergeTabState;
  using microide::workspace::MergeTrackedConflict;

  const auto model = BuildMergeModel("keep\nbase\n", "keep\nincoming\n", "keep\ncurrent\n");
  Expect(!model.hunks.empty(), "fixture should produce a conflict hunk");

  MergeTabState tab;
  tab.model = model;
  tab.conflicts.push_back(MergeTrackedConflict{.hunk_index = 0, .valid = true});

  const auto to_vector = [](std::span<const std::string> lines) {
    return std::vector<std::string>(lines.begin(), lines.end());
  };

  const std::span<const std::string> incoming = EnsureMergePreviewLines(
      tab, 0, microide::compare::MergeChoice::Incoming);
  Expect(to_vector(incoming) ==
             MergeChoiceLines(tab.model.hunks[0], microide::compare::MergeChoice::Incoming),
         "preview should equal MergeChoiceLines for the chosen side");
  const std::string* cached_ptr = tab.preview_lines_cache.data();

  EnsureMergePreviewLines(tab, 0, microide::compare::MergeChoice::Incoming);
  Expect(tab.preview_lines_cache.data() == cached_ptr,
         "an identical key must return the cache without rebuilding");

  const std::span<const std::string> current = EnsureMergePreviewLines(
      tab, 0, microide::compare::MergeChoice::Current);
  Expect(to_vector(current) ==
             MergeChoiceLines(tab.model.hunks[0], microide::compare::MergeChoice::Current),
         "changing the choice must rebuild with the new content");

  ++tab.model_revision;
  EnsureMergePreviewLines(tab, 0, microide::compare::MergeChoice::Current);
  Expect(to_vector(tab.preview_lines_cache) ==
             MergeChoiceLines(tab.model.hunks[0], microide::compare::MergeChoice::Current),
         "a model-revision bump must rebuild but stay correct");

  Expect(EnsureMergePreviewLines(tab, 5, microide::compare::MergeChoice::Incoming).empty(),
         "an out-of-range conflict index returns an empty span");

  MergeTabState invalid_tab;
  invalid_tab.model = model;
  invalid_tab.conflicts.push_back(MergeTrackedConflict{.hunk_index = 0, .valid = false});
  Expect(EnsureMergePreviewLines(invalid_tab, 0, microide::compare::MergeChoice::Incoming).empty(),
         "an invalid conflict returns an empty span");
}

void TestMergePreviewLayoutIsTabAware() {
  const editor::LayoutLine layout =
      editor::TextLayout::BuildVisibleLine("\tabc", 0,
                                           8, 4);
  Expect(layout.visual_columns >= 4 + 3,
         "a leading tab must expand to tab_size visual columns plus the trailing glyphs");
}

void RegisterMergeModelTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MergeModel/FarApartEditsInARepetitiveFileDoNotConflict",
          TestMergeFarApartEditsInARepetitiveFileDoNotConflict);
  AddTest(tests, "MergeModel/SidesThatDisagreeOnTheFinalNewlineMergeWithoutABlankLine",
          TestSidesThatDisagreeOnTheFinalNewlineMergeWithoutABlankLine);
  AddTest(tests, "MergeModel/ChoiceLabelsRoundTrip", TestMergeChoiceLabelsRoundTrip);
  AddTest(tests, "Merge/EnsureMergePreviewLinesCachesByKey",
          TestEnsureMergePreviewLinesCachesByKey);
  AddTest(tests, "Merge/PreviewLayoutIsTabAware", TestMergePreviewLayoutIsTabAware);
  AddTest(tests, "Merge/SingleSidedChange", TestMergeSingleSidedChange);
  AddTest(tests, "Merge/IndependentChanges", TestMergeIndependentChanges);
  AddTest(tests, "Merge/ConflictChoiceHandling", TestMergeConflictChoiceHandling);
  AddTest(tests, "Merge/IdenticalInsertions", TestMergeIdenticalInsertions);
  AddTest(tests, "Merge/BothChoiceConcatenatesConflictInsertions",
          TestMergeBothChoiceConcatenatesConflictInsertions);
  AddTest(tests, "Merge/RandomTriplesAgreeWithGitMergeFile",
          TestMergeRandomTriplesAgreeWithGitMergeFile);
  AddTest(tests, "Merge/TouchingChangesAreOneConflict",
          TestMergeTouchingChangesAreOneConflict);
  AddTest(tests, "Merge/ChoiceLabels", TestMergeChoiceLabels);
  AddTest(tests, "Merge/BootstrapMergeResultTextUsesOneTimeChoices",
          TestBootstrapMergeResultTextUsesOneTimeChoices);
  AddTest(tests, "Merge/ModelLinesSurviveCopyAndMove", TestMergeModelLinesSurviveCopyAndMove);
  AddTest(tests, "Merge/ResultTextHonorsRequestedLineEnding",
          TestMergeResultTextHonorsRequestedLineEnding);
  AddTest(tests, "Merge/LargeInputsUseSharedFallbackDiff",
          TestMergeLargeInputsUseSharedFallbackDiff);
  AddTest(tests, "Merge/SharedDeletionResolves", TestMergeSharedDeletionResolves);
}

}
