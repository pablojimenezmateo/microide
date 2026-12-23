#include "TestSupport.h"

#include <filesystem>
#include <string>
#include <vector>

#include "editor/CompletionFilter.h"
#include "editor/TextViewport.h"
#include "workspace/assist/AssistProviderMerge.h"
#include "workspace/assist/ReferenceListing.h"
#include "workspace/services/AssistService.h"

namespace microide::tests {

using microide::editor::TextViewport;
using microide::workspace::CodeActionAssist;
namespace assist = microide::workspace::assist;
namespace assist_merge = microide::workspace::assist_merge;
namespace reference_listing = microide::workspace::reference_listing;

namespace {

std::vector<std::string> RankLabels(const std::vector<std::string>& primary,
                                    const std::vector<std::string>& secondary) {
  return assist_merge::RankedUnion(primary, secondary,
                                   [](const std::string& item) { return item; });
}

}

void RegisterAssistServiceTests(std::vector<TestCase>& tests) {
  tests.push_back({"AssistService/ResultIsStaleDropsClosedBuffer", [] {
                     Expect(assist::ResultIsStale(nullptr, "/proj/a.cpp"),
                            "a null active viewport (buffer closed) must be treated as stale");
                   }});

  tests.push_back({"AssistService/ResultIsStaleDropsSwitchedPath", [] {
                     TextViewport other;
                     other.LoadContent("other\n", "/proj/b.cpp");
                     Expect(assist::ResultIsStale(&other, "/proj/a.cpp"),
                            "a response for a.cpp must be stale once b.cpp is the active buffer");
                   }});

  tests.push_back({"AssistService/ResultIsFreshForMatchingPath", [] {
                     TextViewport same;
                     same.LoadContent("same\n", "/proj/a.cpp");
                     Expect(!assist::ResultIsStale(&same, "/proj/a.cpp"),
                            "a response for the still-active buffer path must be applied");
                   }});

  tests.push_back({"AssistService/RankedUnionPrimaryFirstDedupes", [] {
                     const std::vector<std::string> merged =
                         RankLabels({"lsp_a", "shared"}, {"shared", "plugin_b"});
                     Expect(merged.size() == 3,
                            "the union of two sources should drop the duplicate key");
                     Expect(merged[0] == "lsp_a" && merged[1] == "shared" &&
                                merged[2] == "plugin_b",
                            "primary items rank first and win the shared-key tie");
                   }});

  tests.push_back({"AssistService/RankedUnionOneSourceEmpty", [] {
                     Expect(RankLabels({}, {"only_plugin"}) ==
                                std::vector<std::string>{"only_plugin"},
                            "an empty primary yields the secondary source verbatim");
                     Expect(RankLabels({"only_lsp"}, {}) ==
                                std::vector<std::string>{"only_lsp"},
                            "an empty secondary yields the primary source verbatim");
                   }});

  tests.push_back({"AssistService/RankedUnionBothEmpty", [] {
                     Expect(RankLabels({}, {}).empty(),
                            "the union of two empty sources is empty");
                   }});

  tests.push_back({"AssistService/RankedUnionLargeListsDedupeIdentically", [] {
                     std::vector<std::string> primary;
                     std::vector<std::string> secondary;
                     for (int i = 0; i < 200; ++i) {
                       primary.push_back("p_" + std::to_string(i));
                     }
                     for (int i = 0; i < 200; ++i) {
                       secondary.push_back("p_" + std::to_string(i));
                     }
                     for (int i = 0; i < 200; ++i) {
                       secondary.push_back("s_" + std::to_string(i));
                       secondary.push_back("s_" + std::to_string(i));
                     }
                     const std::vector<std::string> merged = RankLabels(primary, secondary);
                     Expect(merged.size() == 400, "200 primary + 200 unique secondary keys survive");
                     for (int i = 0; i < 200; ++i) {
                       Expect(merged[static_cast<std::size_t>(i)] == "p_" + std::to_string(i),
                              "primary items keep their order and rank first");
                       Expect(merged[static_cast<std::size_t>(200 + i)] == "s_" + std::to_string(i),
                              "unique secondary items follow in first-seen order");
                     }
                   }});

  tests.push_back({"AssistService/CodeActionEditsShareAggregateBudget", [] {
                     using microide::workspace::LspClient;
                     const auto make_action = [](std::string title, std::size_t text_bytes) {
                       LspClient::CodeAction action;
                       action.title = std::move(title);
                       LspClient::Range range{};
                       action.edit.changes["file:///tmp/a.cpp"] = {
                           {range, std::string(text_bytes, 'x')}};
                       return action;
                     };
                     const std::size_t big = 10u * 1024 * 1024;
                     std::vector<LspClient::CodeAction> actions;
                     actions.push_back(make_action("first", big));
                     actions.push_back(make_action("second", big));

                     const auto items = CodeActionAssist::TransformLspCodeActions(actions);
                     Expect(items.size() == 2, "both action rows are still present (metadata kept)");
                     Expect(items[0].title == "first" && !items[0].edits.empty() &&
                                !items[0].edits_truncated,
                            "the first action's inline edit fits within the budget");
                     Expect(items[1].title == "second" && items[1].edits.empty() &&
                                items[1].edits_truncated,
                            "the second action's inline edit is dropped (over aggregate budget)");
                   }});

  tests.push_back({"AssistService/ACodeActionWithAnUnusableTargetOffersNoPartOfItsEdit", [] {
                     using microide::workspace::LspClient;
                     LspClient::CodeAction action;
                     action.title = "fix";
                     action.edit.changes["file:///tmp/a.cpp"] = {{LspClient::Range{}, "x"}};
                     action.edit.changes["untitled:Untitled-1"] = {{LspClient::Range{}, "y"}};
                     const auto items = CodeActionAssist::TransformLspCodeActions(std::vector{action});
                     Expect(items.size() == 1 && items[0].edits.empty() && items[0].edits_truncated,
                            "the action is refused when it is chosen, it does not apply to one of its two files");
                   }});

  using assist_merge::ChooseNavigation;
  using assist_merge::NavChoice;
  tests.push_back({"AssistService/NavWaitsForAuthoritativeLsp", [] {
                     Expect(ChooseNavigation(true, true,
                                             false, false,
                                             true) == NavChoice::Pending,
                            "navigation must wait for a pending authoritative LSP source");
                   }});

  tests.push_back({"AssistService/NavLspWinsWhenResolvedWithResult", [] {
                     Expect(ChooseNavigation(true, false, true, false, true) == NavChoice::UseLsp,
                            "a resolved authoritative LSP result wins the tie over the plugin");
                   }});

  tests.push_back({"AssistService/NavFallsToPluginWhenLspEmpty", [] {
                     Expect(ChooseNavigation(true, false, false, false, true) == NavChoice::UsePlugin,
                            "an empty authoritative LSP defers to a resolved plugin result");
                     Expect(ChooseNavigation(true, false, false, true, false) == NavChoice::Pending,
                            "an empty LSP still waits on a pending plugin source");
                   }});

  tests.push_back({"AssistService/NavNoneWhenBothEmpty", [] {
                     Expect(ChooseNavigation(true, false, false, false, false) == NavChoice::None,
                            "both sources resolved empty yields no navigation target");
                   }});

  tests.push_back({"AssistService/NavPluginPreferredWithoutServer", [] {
                     Expect(ChooseNavigation(false, true,
                                             false, false,
                                             true) == NavChoice::UsePlugin,
                            "with no server the plugin result is used immediately");
                   }});

  tests.push_back({"CompletionFilter/FirstCharacterMustStartAWord", [] {
                     using editor::CompletionMatchScore;
                     using editor::kNoCompletionMatch;
                     Expect(CompletionMatchScore("getString", "gs") != kNoCompletionMatch,
                            "a camelCase hump is a word start");
                     Expect(CompletionMatchScore("get_size", "gs") != kNoCompletionMatch,
                            "an underscore starts a word");
                     Expect(CompletionMatchScore("index", "x") == kNoCompletionMatch,
                            "a query starting mid-word is noise, not a match");
                     Expect(CompletionMatchScore("index", "dx") == kNoCompletionMatch,
                            "a subsequence whose first byte is not a word start is rejected");
                     Expect(CompletionMatchScore("abc", "abcd") == kNoCompletionMatch,
                            "a query longer than the candidate cannot match");
                     Expect(CompletionMatchScore("anything", "") == 0,
                            "the empty query matches everything at the neutral score");
                   }});

  tests.push_back({"CompletionFilter/ScoresTheBestWordStartNotTheFirst", [] {
                     Expect(editor::CompletionMatchScore("Vec_vector", "vector") ==
                                editor::CompletionMatchScore("x_vector", "vector"),
                            "the score is the best alignment, not the first one found");
                   }});

  tests.push_back({"CompletionFilter/MarksTheCharactersOfTheBestAlignment", [] {
                     const auto marks = [](std::string_view candidate, std::string_view query) {
                       std::vector<std::size_t> at;
                       editor::ForEachCompletionMatch(candidate, query, [&](std::size_t i) { at.push_back(i); });
                       return at;
                     };
                     Expect(marks("getString", "gs") == std::vector<std::size_t>{0, 3},
                            "the g and the hump's S are the matched characters");
                     Expect(marks("Vec_vector", "vector") == std::vector<std::size_t>{4, 5, 6, 7, 8, 9},
                            "the marks follow the best-scoring start, the exact-case word");
                     Expect(marks("index", "dx").empty(), "a candidate that does not match marks nothing");
                     Expect(marks("anything", "").empty(), "the empty query marks nothing");
                   }});

  tests.push_back({"CompletionFilter/RanksPrefixAndContiguityFirstAndIsStable", [] {
                     const std::vector<std::string> labels = {
                         "getSomethingElseString", "beta", "getString", "GetString", "gs_x",
                         "getstring_tail"};
                     std::vector<std::pair<int, std::uint32_t>> scratch;
                     std::vector<std::uint32_t> out;
                     editor::RankCompletionCandidates(
                         labels.size(), "getStr",
                         [&](std::size_t i) { return std::string_view(labels[i]); }, scratch, out);
                     Expect(!out.empty() && labels[out[0]] == "getString",
                            "the exact-case contiguous prefix ranks first");
                     bool has_beta = false;
                     for (const std::uint32_t i : out) has_beta = has_beta || labels[i] == "beta";
                     Expect(!has_beta, "a non-matching candidate is filtered out");
                     std::size_t pos_tight = 0, pos_loose = 0;
                     for (std::size_t r = 0; r < out.size(); ++r) {
                       if (labels[out[r]] == "getstring_tail") pos_tight = r;
                       if (labels[out[r]] == "getSomethingElseString") pos_loose = r;
                     }
                     Expect(pos_tight < pos_loose,
                            "a contiguous match outranks one that skips most of the label");

                     editor::RankCompletionCandidates(
                         labels.size(), "",
                         [&](std::size_t i) { return std::string_view(labels[i]); }, scratch, out);
                     Expect(out.size() == labels.size() && out[0] == 0 && out[5] == 5,
                            "an empty word keeps every candidate in the sources' order");
                   }});

  tests.push_back({"AssistService/RankedUnionMovedViewKeysDedupeLikeTheCopy", [] {
                     for (const std::size_t count : {std::size_t{5}, std::size_t{300}}) {
                       std::vector<std::string> primary;
                       std::vector<std::string> secondary;
                       for (std::size_t i = 0; i < count; ++i) {
                         primary.push_back("k" + std::to_string(i));
                         secondary.push_back("k" + std::to_string(i % 3 == 0 ? i : i + count));
                       }
                       const auto view_of = [](const std::string& item) -> std::string_view {
                         return item;
                       };
                       const std::vector<std::string> copied =
                           assist_merge::RankedUnion(primary, secondary, view_of);
                       const std::vector<std::string> moved = assist_merge::RankedUnion(
                           std::move(primary), std::move(secondary), view_of);
                       Expect(moved == copied,
                              "moving short (SSO) labels must not corrupt the dedup keys");
                     }
                   }});

  tests.push_back({"AssistService/ReferenceListingReadsEachFileOnceWithEverySnippet", [] {
                     TemporaryDirectory temp;
                     const std::filesystem::path big = temp.path() / "big.txt";
                     std::string text;
                     for (int i = 1; i <= 40000; ++i) {
                       text += "line " + std::to_string(i) + "\n";
                     }
                     WriteFile(big, text);
                     reference_listing::Request request;
                     request.root = temp.path();
                     request.lead.push_back("lead");
                     request.entries.push_back(reference_listing::Entry{
                         .heading = "head",
                         .path = big,
                         .line = 30000,
                         .column = reference_listing::Column::PluginByte(3),
                         .separator_after = true});
                     request.entries.push_back(reference_listing::Entry{
                         .path = big,
                         .line = 1,
                         .column = reference_listing::Column::LspCharacter(
                             0, microide::workspace::lsp_encoding::PositionEncoding::Utf16)});
                     const std::vector<std::string> lines = reference_listing::Render(request);
                     const std::vector<std::string> expected = {
                         "lead", "head", "big.txt:30000:3", "   29999 | line 29999",
                         " > 30000 | line 30000", "   30001 | line 30001", "",
                         "big.txt:1:1", " > 1 | line 1", "   2 | line 2"};
                     Expect(lines == expected,
                            "two references far apart in one big file both get their snippet");
                   }});

  tests.push_back({"AssistService/ReferenceListingPrefersCapturedBufferLines", [] {
                     TemporaryDirectory temp;
                     const std::filesystem::path file = temp.path() / "a.txt";
                     WriteFile(file, "disk one\ndisk two\n");
                     reference_listing::Request request;
                     request.entries.push_back(reference_listing::Entry{
                         .path = file,
                         .line = 1,
                         .column = reference_listing::Column::PluginByte(1),
                         .snippet_captured = true,
                         .captured_first_line = 1,
                         .captured_lines = {"buffer one", "buffer two"}});
                     const std::vector<std::string> lines = reference_listing::Render(request);
                     Expect(lines.size() == 3 && lines[1] == " > 1 | buffer one" &&
                                lines[2] == "   2 | buffer two",
                            "an open buffer's unsaved text is listed, not the file on disk");
                   }});
}

}
