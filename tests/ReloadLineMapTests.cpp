#include "TestSupport.h"

#include "editor/ReloadLineMap.h"
#include "editor/TextBuffer.h"

#include <algorithm>
#include <random>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::editor::ReloadLineMap;
using microide::editor::TextBuffer;

TextBuffer Buffer(const std::vector<std::string>& lines) {
  TextBuffer buffer;
  buffer.Reset(lines);
  return buffer;
}

std::vector<std::string> Numbered(std::size_t count) {
  std::vector<std::string> lines;
  for (std::size_t index = 0; index < count; ++index) {
    lines.push_back("line " + std::to_string(index));
  }
  return lines;
}

std::size_t EqualLinesFromTheStart(const TextBuffer& a, const TextBuffer& b) {
  std::size_t lines = 0;
  while (lines < std::min(a.size(), b.size()) && a.LineView(lines) == b.LineView(lines)) {
    ++lines;
  }
  return lines;
}

std::size_t EqualLinesFromTheEnd(const TextBuffer& a, const TextBuffer& b, std::size_t max_lines) {
  std::size_t lines = 0;
  while (lines < max_lines && a.LineView(a.size() - 1 - lines) == b.LineView(b.size() - 1 - lines)) {
    ++lines;
  }
  return lines;
}

void TestCommonLinesAreCountedAsLineByLine() {
  std::mt19937 random(20261227);
  const auto below = [&random](std::size_t bound) { return static_cast<std::size_t>(random() % bound); };
  const auto random_line = [&](std::size_t longest) {
    std::string line;
    const std::size_t length = below(longest + 1);
    for (std::size_t i = 0; i < length; ++i) {
      line.push_back(static_cast<char>('a' + below(2)));
    }
    return line;
  };
  for (int round = 0; round < 600; ++round) {
    const std::size_t longest = round % 20 == 0 ? 5000 : 3;
    std::vector<std::string> lines;
    const std::size_t count = below(longest == 3 ? 12 : 60);
    for (std::size_t i = 0; i < count; ++i) {
      lines.push_back(random_line(longest));
    }
    const TextBuffer before = Buffer(lines);
    TextBuffer after = Buffer(lines);
    const std::size_t edits = below(4);
    for (std::size_t edit = 0; edit < edits; ++edit) {
      const std::size_t start = below(after.size() + 1);
      const std::size_t removed = below(std::min<std::size_t>(after.size() - start, 2) + 1);
      std::vector<std::string> inserted;
      const std::size_t added = below(3);
      for (std::size_t i = 0; i < added; ++i) {
        inserted.push_back(random_line(longest));
      }
      after.ReplaceLineRange(start, removed, inserted);
    }
    const std::string where = "round " + std::to_string(round);
    const std::size_t prefix = EqualLinesFromTheStart(before, after);
    Expect(before.CommonPrefixLines(after) == prefix, where + ": lines equal from the start");
    const std::size_t rest = std::min(before.size(), after.size()) - prefix;
    Expect(before.CommonSuffixLines(after, rest) == EqualLinesFromTheEnd(before, after, rest),
           where + ": lines equal from the end");
    Expect(before.SameTextAs(after) == (before.size() == after.size() && prefix == before.size()),
           where + ": the same text");
  }
}

void TestALineThatSurvivesKeepsItsText() {
  std::vector<std::string> after = Numbered(40);
  after.insert(after.begin() + 5, {"new a", "new b", "new c"});
  after.erase(after.begin() + 23);
  const TextBuffer before_buffer = Buffer(Numbered(40));
  const TextBuffer after_buffer = Buffer(after);
  const ReloadLineMap map = ReloadLineMap::Between(before_buffer, after_buffer);
  for (const std::size_t line : {0UL, 4UL, 5UL, 19UL, 21UL, 39UL}) {
    const std::size_t mapped = map.Map(line);
    Expect(mapped < after.size() && after[mapped] == "line " + std::to_string(line),
           "line " + std::to_string(line) + " follows its text to " + std::to_string(mapped));
  }
  Expect(map.diffed(), "a small file is diffed");
  Expect(map.unchanged_prefix() == 5, "the lines before the first change are its unchanged prefix");
}

void TestAReplacedLineStaysAtItsPlaceInTheHunk() {
  std::vector<std::string> after = Numbered(10);
  after[4] = "four rewritten";
  after[5] = "five rewritten";
  const TextBuffer before_buffer = Buffer(Numbered(10));
  const TextBuffer after_buffer = Buffer(after);
  const ReloadLineMap map = ReloadLineMap::Between(before_buffer, after_buffer);
  Expect(map.Map(4) == 4 && map.Map(5) == 5, "a rewritten line is where its replacement is");
  Expect(!map.Survivor(4).has_value() && map.Survivor(3) == 3 && map.Survivor(6) == 6,
         "a rewritten line has no survivor; the lines around it do");
  std::vector<std::string> shorter = Numbered(10);
  shorter.erase(shorter.begin() + 4, shorter.begin() + 7);
  shorter.insert(shorter.begin() + 4, "one line for three");
  const TextBuffer shorter_buffer = Buffer(shorter);
  const ReloadLineMap shrink = ReloadLineMap::Between(before_buffer, shorter_buffer);
  Expect(shrink.Map(6) == 4 && shrink.Map(7) == 5,
         "a line past a shorter replacement's end stays in it, and the next survivor follows its text");
}

void TestADeletedLineGoesToTheNearestSurvivor() {
  std::vector<std::string> after = Numbered(20);
  after.erase(after.begin() + 6, after.begin() + 11);
  const TextBuffer before_buffer = Buffer(Numbered(20));
  const TextBuffer after_buffer = Buffer(after);
  const ReloadLineMap map = ReloadLineMap::Between(before_buffer, after_buffer);
  Expect(after[map.Map(6)] == "line 5" && after[map.Map(7)] == "line 5",
         "deleted lines near the block's start go to the line before it");
  Expect(after[map.Map(8)] == "line 11", "a tie goes to the line that moved up into place");
  Expect(after[map.Map(10)] == "line 11", "deleted lines near the block's end go to the line after it");
  std::vector<std::string> tail = Numbered(20);
  tail.resize(12);
  const TextBuffer tail_buffer = Buffer(tail);
  const ReloadLineMap cut = ReloadLineMap::Between(before_buffer, tail_buffer);
  Expect(cut.Map(19) == 11, "a line cut from the end goes to the new last line");
  const TextBuffer head_cut = Buffer({"line 15", "line 16"});
  const ReloadLineMap from_start = ReloadLineMap::Between(Buffer(Numbered(17)), head_cut);
  Expect(from_start.Map(0) == 0 && from_start.Map(16) == 1, "a line cut from the start goes to the new first line");
}

void TestAHugeRewriteIsNotDiffed() {
  std::vector<std::string> after = Numbered(ReloadLineMap::kMaxDiffedLines);
  for (std::string& line : after) {
    line += " changed";
  }
  after.front() = "line 0";
  after.back() = "line " + std::to_string(ReloadLineMap::kMaxDiffedLines - 1);
  const TextBuffer before_buffer = Buffer(Numbered(ReloadLineMap::kMaxDiffedLines));
  const TextBuffer after_buffer = Buffer(after);
  const ReloadLineMap map = ReloadLineMap::Between(before_buffer, after_buffer);
  Expect(!map.diffed(), "past the cap the changed middle is not diffed");
  Expect(map.Map(0) == 0 && map.Map(500) == 500 &&
             map.Map(ReloadLineMap::kMaxDiffedLines - 1) == ReloadLineMap::kMaxDiffedLines - 1,
         "its prefix and suffix still follow their text, and the middle keeps its line numbers");
}

}

void RegisterReloadLineMapTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ReloadLineMap/CommonLinesAreCountedAsLineByLine", TestCommonLinesAreCountedAsLineByLine);
  AddTest(tests, "ReloadLineMap/ALineThatSurvivesKeepsItsText", TestALineThatSurvivesKeepsItsText);
  AddTest(tests, "ReloadLineMap/AReplacedLineStaysAtItsPlaceInTheHunk", TestAReplacedLineStaysAtItsPlaceInTheHunk);
  AddTest(tests, "ReloadLineMap/ADeletedLineGoesToTheNearestSurvivor", TestADeletedLineGoesToTheNearestSurvivor);
  AddTest(tests, "ReloadLineMap/AHugeRewriteIsNotDiffed", TestAHugeRewriteIsNotDiffed);
}

}
