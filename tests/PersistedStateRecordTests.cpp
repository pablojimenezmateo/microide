#include "TestSupport.h"

#include "persistence/PersistedRecord.h"
#include "persistence/PersistedRecordReader.h"
#include "persistence/PersistedRecordWriter.h"
#include "workspace/persistence/PersistenceService.h"
#include "workspace/persistence/RecentsService.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"
#include "workspace/TerminalPaneLayout.h"
#include "workspace/state/WorkspaceProjectState.h"

#include <array>
#include <cmath>
#include <limits>
#include <cstddef>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::DecodeDebugStateRecord;
using microide::workspace::DecodeMruRecord;
using microide::workspace::DecodeNoteRemindersRecord;
using microide::workspace::DecodeNotesLayoutRecord;
using microide::workspace::DecodeProjectConfigRecord;
using microide::workspace::DecodeProjectSessionRecord;
using microide::workspace::DecodeUserConfigRecord;
using microide::workspace::DecodeWorkspaceSessionRecord;
using microide::workspace::EncodeDebugStateRecord;
using microide::workspace::EncodeMruRecord;
using microide::workspace::EncodeNoteRemindersRecord;
using microide::workspace::EncodeNotesLayoutRecord;
using microide::workspace::PersistedNotesLayoutState;
using microide::workspace::EncodeProjectConfigRecord;
using microide::workspace::EncodeProjectSessionRecord;
using microide::workspace::EncodeUserConfigRecord;
using microide::workspace::EncodeWorkspaceSessionRecord;
using microide::workspace::PersistedBreakpoint;
using microide::workspace::PersistedDebugState;
using microide::workspace::PersistedEditorGroupState;
using microide::workspace::PersistedEditorTabState;
using microide::workspace::PersistedFileBreakpoints;
using microide::workspace::PersistedFunctionBreakpoint;
using microide::workspace::PersistedLaunchConfig;
using microide::workspace::PersistedMruState;
using microide::workspace::PersistedNoteReminder;
using microide::workspace::PersistedNoteRemindersState;
using microide::workspace::PersistedProjectConfigState;
using microide::workspace::PersistedRecentFile;
using microide::workspace::PersistedProjectSessionState;
using microide::workspace::PersistedUserConfigState;
using microide::workspace::PersistedWorkspaceSessionState;

void TestPersistedStateConfigDedupesDuplicateSettingIds() {
  PersistedUserConfigState user{
      .ui_scale = 1.0f,
      .settings = {{"editor.tab_size", "2"}, {"other", "x"}, {"editor.tab_size", "8"}},
  };
  std::vector<std::byte> encoded;
  Expect(EncodeUserConfigRecord(user, &encoded), "encode should succeed");
  PersistedUserConfigState decoded;
  Expect(DecodeUserConfigRecord(encoded, &decoded), "decode should succeed");

  int tab_size_count = 0;
  std::string tab_size_value;
  for (const auto& [id, value] : decoded.settings) {
    if (id == "editor.tab_size") {
      ++tab_size_count;
      tab_size_value = value;
    }
  }
  Expect(tab_size_count == 1, "a duplicate setting id must decode to exactly one entry");
  Expect(tab_size_value == "8", "the last value wins for a duplicate setting id");
}

void TestPersistedStateConfigDedupesDisabledIds() {
  PersistedUserConfigState user{
      .ui_scale = 1.0f,
      .disabled_keybinding_ids = {"a", "a", "b", "a"},
      .disabled_plugin_ids = {"p", "p"},
  };
  std::vector<std::byte> encoded;
  Expect(EncodeUserConfigRecord(user, &encoded), "encode should succeed");
  PersistedUserConfigState decoded;
  Expect(DecodeUserConfigRecord(encoded, &decoded), "decode should succeed");
  Expect(decoded.disabled_keybinding_ids.size() == 2,
         "duplicate disabled keybinding ids dedupe to the unique set");
  Expect(decoded.disabled_plugin_ids.size() == 1, "duplicate disabled plugin ids dedupe");
}

void TestPersistedStateCommitDraftBodyBudget() {
  using microide::workspace::PersistedCommitDraftState;

  PersistedProjectConfigState ok_config;
  ok_config.commit_draft = PersistedCommitDraftState{
      .head_oid = "abc123", .branch_name = "main", .subject = "fix", .body = "details\n"};
  std::vector<std::byte> ok_encoded;
  Expect(EncodeProjectConfigRecord(ok_config, &ok_encoded), "encode normal draft");
  PersistedProjectConfigState ok_decoded;
  Expect(DecodeProjectConfigRecord(ok_encoded, &ok_decoded), "decode normal draft");
  Expect(ok_decoded.commit_draft.has_value() && ok_decoded.commit_draft->subject == "fix",
         "a normal commit draft round-trips");

  PersistedProjectConfigState big_config;
  big_config.commit_draft = PersistedCommitDraftState{
      .head_oid = "abc123",
      .branch_name = "main",
      .subject = "fix",
      .body = std::string((1u << 20) + 1, 'x'),
  };
  std::vector<std::byte> big_encoded;
  Expect(EncodeProjectConfigRecord(big_config, &big_encoded),
         "encode still writes the oversized draft bytes");
  PersistedProjectConfigState big_decoded;
  Expect(!DecodeProjectConfigRecord(big_encoded, &big_decoded),
         "decode must fail closed on an over-budget commit-draft body");
}

void TestPersistedStateUserAndProjectConfigRecordRoundTrip() {
  PersistedUserConfigState user{
      .ui_scale = 1.5f,
      .settings = {{"theme", "solarized"}, {"diagnostics.inline", "true"}},
      .disabled_keybinding_ids = {"terminal.focus", "sidebar.toggle"},
      .disabled_plugin_ids = {"eslint", "prettier"},
  };
  std::vector<std::byte> encoded_user;
  Expect(EncodeUserConfigRecord(user, &encoded_user), "user config record encode should succeed");
  PersistedUserConfigState decoded_user;
  Expect(DecodeUserConfigRecord(encoded_user, &decoded_user), "user config record decode should succeed");
  Expect(std::fabs(decoded_user.ui_scale - 1.5f) < 0.0001f, "user config ui scale should round-trip");
  Expect(decoded_user.settings.size() == 2 && decoded_user.settings[1].first == "diagnostics.inline",
         "user config settings should round-trip");
  Expect(decoded_user.disabled_keybinding_ids.size() == 2 &&
             decoded_user.disabled_keybinding_ids[0] == "terminal.focus",
         "user config disabled keybindings should round-trip");
  Expect(decoded_user.disabled_plugin_ids.size() == 2 &&
             decoded_user.disabled_plugin_ids[0] == "eslint" &&
             decoded_user.disabled_plugin_ids[1] == "prettier",
         "user config disabled plugins should round-trip");

  PersistedProjectConfigState project{
      .legacy_colorscheme_name = "sunrise",
      .settings = {{"editor.wrap", "word"}},
      .commit_draft = std::nullopt,
      .branch_review = {},
  };
  std::vector<std::byte> encoded_project;
  Expect(EncodeProjectConfigRecord(project, &encoded_project),
         "project config record encode should succeed");
  PersistedProjectConfigState decoded_project;
  Expect(DecodeProjectConfigRecord(encoded_project, &decoded_project),
         "project config record decode should succeed");
  Expect(decoded_project.legacy_colorscheme_name.empty(),
         "a project config no longer writes a colour scheme: the scheme is one global setting");
  Expect(decoded_project.settings.size() == 1 && decoded_project.settings[0].second == "word",
         "project config settings should round-trip");

  constexpr std::uint16_t kLegacyColorschemeTag = 5;
  constexpr std::uint16_t kLegacyProjectBaseColorTag = 6;
  std::vector<std::byte> legacy_name;
  microide::persistence::PrimitiveWriter name_writer(&legacy_name);
  std::vector<std::byte> legacy_color;
  microide::persistence::PrimitiveWriter color_writer(&legacy_color);
  Expect(name_writer.WriteString("dukelight-tc") && color_writer.WriteU8(0x12) && color_writer.WriteU8(0x34) &&
             color_writer.WriteU8(0x56) && color_writer.WriteU8(0x78),
         "a scheme name and a project colour as older versions wrote them");
  std::vector<std::byte> with_legacy = encoded_project;
  Expect(microide::persistence::AppendTaggedRecord(kLegacyColorschemeTag, legacy_name, &with_legacy) &&
             microide::persistence::AppendTaggedRecord(kLegacyProjectBaseColorTag, legacy_color, &with_legacy),
         "an older project config carries both records");
  PersistedProjectConfigState decoded_legacy;
  Expect(DecodeProjectConfigRecord(with_legacy, &decoded_legacy) &&
             decoded_legacy.legacy_colorscheme_name == "dukelight-tc" && decoded_legacy.settings == project.settings,
         "an older scheme name is read for the one-time migration, its project colour is skipped, the rest loads");

  constexpr std::uint16_t kRetiredSidebarPolicyTag = 8;
  std::vector<std::byte> retired_policy;
  microide::persistence::PrimitiveWriter policy_writer(&retired_policy);
  Expect(policy_writer.WriteString("git") && policy_writer.WriteBool(true) && policy_writer.WriteI32(0),
         "a sidebar policy as older versions wrote it");
  std::vector<std::byte> older_project = encoded_project;
  Expect(microide::persistence::AppendTaggedRecord(kRetiredSidebarPolicyTag, retired_policy, &older_project),
         "an older project config carries a sidebar policy record");
  PersistedProjectConfigState decoded_older;
  Expect(DecodeProjectConfigRecord(older_project, &decoded_older) && decoded_older.settings == project.settings,
         "a retired sidebar policy record is skipped and the rest of the project config still loads");
}


void TestPersistedStateConfigRecordsRoundTripRandomContent() {
  std::uint64_t state = 0xC0FFEE1234567890ull;
  const auto next = [&state](std::uint64_t bound) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return bound == 0 ? 0 : static_cast<std::size_t>(state % bound);
  };
  static constexpr const char* kAtoms[] = {"a", "Z", "0", " ", "\n", "\t", "\r", "=", ":", "\"",
                                           "\\", "é", "中", "😀", "\x01", "\x7f", "x.y", ""};
  const auto random_string = [&](std::size_t max_atoms, bool allow_nul) {
    std::string out;
    const std::size_t atoms = next(max_atoms + 1);
    for (std::size_t i = 0; i < atoms; ++i) {
      out += kAtoms[next(std::size(kAtoms))];
    }
    if (allow_nul && next(8) == 0) {
      out.push_back('\0');
      out += "after";
    }
    if (next(16) == 0) {
      out.append(3000, 'w');
    }
    return out;
  };
  for (int round = 0; round < 40; ++round) {
    PersistedUserConfigState user;
    user.ui_scale = 0.5f + static_cast<float>(next(300)) / 100.0f;
    const std::size_t settings = next(6);
    for (std::size_t i = 0; i < settings; ++i) {
      user.settings.emplace_back("k" + std::to_string(round) + "." + std::to_string(i) +
                                     std::string(next(2), '-'),
                                 random_string(6, true));
    }
    const std::size_t keybindings = next(5);
    for (std::size_t i = 0; i < keybindings; ++i) {
      user.disabled_keybinding_ids.push_back(std::to_string(i) + random_string(3, false));
    }
    const std::size_t plugins = next(5);
    for (std::size_t i = 0; i < plugins; ++i) {
      user.disabled_plugin_ids.push_back(std::to_string(i) + random_string(3, false));
    }
    std::vector<std::byte> encoded;
    Expect(EncodeUserConfigRecord(user, &encoded), "user config encodes");
    PersistedUserConfigState decoded;
    const auto dump = [](const std::string& text) {
      std::string out;
      for (const unsigned char c : text) {
        if (c >= 0x20 && c < 0x7f) out.push_back(static_cast<char>(c));
        else { char buf[8]; std::snprintf(buf, sizeof(buf), "\\x%02x", c); out += buf; }
      }
      if (out.size() > 60) out = out.substr(0, 60) + "...(" + std::to_string(text.size()) + ")";
      return out;
    };
    std::string inputs;
    for (const auto& [k, v] : user.settings) inputs += "[" + dump(k) + "=" + dump(v) + "]";
    for (const auto& id : user.disabled_keybinding_ids) inputs += "{kb " + dump(id) + "}";
    for (const auto& id : user.disabled_plugin_ids) inputs += "{pl " + dump(id) + "}";
    Expect(DecodeUserConfigRecord(encoded, &decoded),
           ("user config decodes; inputs=" + inputs + " bytes=" + std::to_string(encoded.size()))
               .c_str());
    Expect(std::fabs(decoded.ui_scale - user.ui_scale) < 0.0001f, "ui scale round-trips");
    Expect(decoded.settings == user.settings,
           ("round " + std::to_string(round) + ": settings round-trip byte for byte").c_str());
    Expect(decoded.disabled_keybinding_ids == user.disabled_keybinding_ids,
           "disabled keybinding ids round-trip");
    Expect(decoded.disabled_plugin_ids == user.disabled_plugin_ids, "disabled plugin ids round-trip");

    PersistedProjectConfigState project;
    const std::size_t project_settings = next(6);
    for (std::size_t i = 0; i < project_settings; ++i) {
      project.settings.emplace_back("p" + std::to_string(round) + "." + std::to_string(i),
                                    random_string(6, true));
    }
    std::vector<std::byte> encoded_project;
    Expect(EncodeProjectConfigRecord(project, &encoded_project), "project config encodes");
    PersistedProjectConfigState decoded_project;
    Expect(DecodeProjectConfigRecord(encoded_project, &decoded_project), "project config decodes");
    Expect(decoded_project.settings == project.settings,
           ("round " + std::to_string(round) + ": project settings round-trip byte for byte").c_str());
  }
}


void TestPersistedStateConfigRecordDropsOnlyTheInvalidSettingId() {
  PersistedUserConfigState user{
      .ui_scale = 1.25f,
      .settings = {{"editor.tab_size", "2"}, {"has space", "x"}, {"", "y"}, {"theme", "dark"}},
      .disabled_keybinding_ids = {"terminal.focus"},
      .disabled_plugin_ids = {"eslint"},
  };
  std::vector<std::byte> encoded;
  Expect(EncodeUserConfigRecord(user, &encoded), "the record encodes");
  PersistedUserConfigState decoded;
  Expect(DecodeUserConfigRecord(encoded, &decoded), "the record decodes despite the bad ids");
  Expect(decoded.settings.size() == 2 && decoded.settings[0].first == "editor.tab_size" &&
             decoded.settings[1].first == "theme",
         "the valid settings survive, in order");
  Expect(decoded.disabled_keybinding_ids.size() == 1 && decoded.disabled_plugin_ids.size() == 1,
         "the disabled ids survive");
  const std::string bytes(reinterpret_cast<const char*>(encoded.data()), encoded.size());
  Expect(bytes.find("has space") == std::string::npos, "an invalid id is not written");

  PersistedProjectConfigState project{
      .legacy_colorscheme_name = {},
      .settings = {{"bad key", "1"}, {"editor.wrap", "word"}},
  };
  std::vector<std::byte> encoded_project;
  Expect(EncodeProjectConfigRecord(project, &encoded_project), "the project record encodes");
  PersistedProjectConfigState decoded_project;
  Expect(DecodeProjectConfigRecord(encoded_project, &decoded_project), "and decodes");
  Expect(decoded_project.settings.size() == 1 && decoded_project.settings[0].first == "editor.wrap",
         "the project's valid setting survives alone");
}

void TestARecordWrittenInPlaceIsTheRecordAppended() {
  using microide::persistence::AppendTaggedRecord;
  using microide::persistence::AppendTaggedRecordWith;
  const std::vector<std::byte> inner_payload{std::byte{1}, std::byte{2}, std::byte{3}};
  std::vector<std::byte> inner;
  Expect(AppendTaggedRecord(7, inner_payload, &inner), "the inner record, appended");
  std::vector<std::byte> appended{std::byte{0xEE}};
  Expect(AppendTaggedRecord(9, inner, &appended), "the outer record, appended from a finished payload");

  std::vector<std::byte> in_place{std::byte{0xEE}};
  Expect(AppendTaggedRecordWith(9, &in_place,
                                [&] {
                                  return AppendTaggedRecordWith(7, &in_place, [&] {
                                    in_place.insert(in_place.end(), inner_payload.begin(), inner_payload.end());
                                    return true;
                                  });
                                }),
         "the same two records, each written where it ends up");
  Expect(in_place == appended, "a record written in place is byte for byte the record appended");

  const std::vector<std::byte> before = in_place;
  Expect(!AppendTaggedRecordWith(11, &in_place,
                                 [&] {
                                   in_place.push_back(std::byte{5});
                                   return false;
                                 }),
         "a payload that fails fails its record");
  Expect(in_place == before, "and leaves nothing of it behind");
}

void TestASessionWithABigBufferIsEncodedIntoOneAllocation() {
  std::string text;
  for (int line = 0; line < 70000; ++line) {
    text += "a line of sixty-odd bytes, like the soak's fifty megabyte files\n";
  }
  PersistedEditorTabState tab;
  tab.kind = "editor";
  tab.path = "/tmp/project/big.txt";
  tab.dirty_snapshot = true;
  tab.buffer = microide::editor::DocumentSnapshot::FromText(text, 70000);
  PersistedProjectSessionState session;
  session.groups.push_back(PersistedEditorGroupState{.tabs = {tab}, .active_tab_index = 0});

  std::vector<std::byte> record;
  Expect(EncodeProjectSessionRecord(session, &record), "encode");
  Expect(record.size() > text.size(), "the record carries the buffer");
  Expect(record.capacity() < record.size() + record.size() / 4,
         "the record is reserved for what it will hold, not grown by doubling: " + std::to_string(record.capacity()) +
             " bytes for " + std::to_string(record.size()));
  PersistedProjectSessionState decoded;
  const bool decodes = DecodeProjectSessionRecord(record, &decoded) && decoded.groups.size() == 1 &&
                       decoded.groups[0].tabs.size() == 1;
  Expect(decodes && decoded.groups[0].tabs[0].buffer.LineCount() == tab.buffer.LineCount(),
         "and decodes to the same buffer: " +
             std::to_string(decodes ? decoded.groups[0].tabs[0].buffer.LineCount() : 0) + " of " +
             std::to_string(tab.buffer.LineCount()) + " lines");
}

std::vector<std::byte> ReadBytes(const std::filesystem::path& path) {
  const std::string text = ReadFile(path);
  std::vector<std::byte> bytes(text.size());
  std::memcpy(bytes.data(), text.data(), text.size());
  return bytes;
}

PersistedProjectSessionState ReadingViewSession() {
  PersistedEditorTabState source;
  source.kind = "editor";
  source.path = "/tmp/project/README.md";
  PersistedEditorTabState view;
  view.kind = std::string(microide::workspace::kPersistedReadingViewKind);
  view.path = "/tmp/project/README.md";
  PersistedEditorTabState other;
  other.kind = "editor";
  other.path = "/tmp/project/plan.md";
  PersistedProjectSessionState session;
  session.groups.push_back(PersistedEditorGroupState{.tabs = {source}, .active_tab_index = 0});
  session.groups.push_back(PersistedEditorGroupState{.tabs = {other, view}, .active_tab_index = 1});
  return session;
}

void ExpectTheReadingViewCameBack(const PersistedProjectSessionState& decoded, const std::string& what) {
  Expect(decoded.groups.size() == 2 && decoded.groups[1].tabs.size() == 2 &&
             decoded.groups[1].tabs[0].path == "/tmp/project/plan.md" &&
             decoded.groups[1].tabs[1].kind == microide::workspace::kPersistedReadingViewKind &&
             decoded.groups[1].tabs[1].path == "/tmp/project/README.md" && decoded.groups[1].active_tab_index == 1,
         what + ": the reading view comes back in its group and position with its document");
}

void TestAReadingViewIsARecordOfItsOwn() {
  std::vector<std::byte> record;
  Expect(EncodeProjectSessionRecord(ReadingViewSession(), &record), "encode");
  const std::string_view bytes(reinterpret_cast<const char*>(record.data()), record.size());
  Expect(bytes.find(microide::workspace::kPersistedReadingViewKind) == std::string_view::npos,
         "a reading view is not an editor tab record of its own kind, which a build without it would open as a file");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(record, &decoded), "decode");
  ExpectTheReadingViewCameBack(decoded, "a round trip");
}

void TestTheReadingViewSeedDecodes() {
  const std::vector<std::byte> seed =
      ReadBytes(TestRoot() / "fuzz/corpora/ProjectSessionRecordFuzz/seed_reading-view");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(seed, &decoded), "the fuzz seed decodes");
  ExpectTheReadingViewCameBack(decoded, "the fuzz seed");
}

PersistedProjectSessionState BuildProjectSessionFixture() {
  PersistedEditorTabState editor_tab;
  editor_tab.kind = "editor";
  editor_tab.path = "/tmp/project/src/main.cpp";
  editor_tab.cursor_line = 12;
  editor_tab.cursor_column = 4;
  editor_tab.scroll_line = 8;
  editor_tab.horizontal_scroll = 2;
  editor_tab.dirty_snapshot = true;
  editor_tab.line_ending = microide::util::LineEnding::CRLF;
  editor_tab.buffer = microide::editor::DocumentSnapshot::FromLines({"line1", "line2"});

  PersistedEditorTabState compare_tab;
  compare_tab.kind = "compare";
  compare_tab.compare_path = "/tmp/project/src/compare.txt";
  compare_tab.compare_left_path = "/tmp/project/src/compare.txt";
  compare_tab.compare_right_path = "/tmp/project/src/compare.txt";
  compare_tab.compare_commit_hash = "abcdef123456";
  compare_tab.compare_commit_short_hash = "abcdef1";
  compare_tab.compare_right_ref = "WORKTREE";
  compare_tab.compare_right_label = "Working tree";
  compare_tab.compare_selected_row = 3;
  compare_tab.compare_scroll_row = 4;
  compare_tab.compare_horizontal_scroll = 5;

  PersistedProjectSessionState session;
  session.sidebar_visible = false;
  session.sidebar_width = 320.0f;
  session.bottom_panel_height = 208.0f;
  session.outgoing_base_choice.kind = microide::workspace::OutgoingBaseChoice::Kind::SpecificRef;
  session.outgoing_base_choice.custom_ref = "release/2.0";
  PersistedEditorGroupState group_zero;
  group_zero.active_tab_index = 1;
  group_zero.tabs = {editor_tab, compare_tab};
  PersistedEditorTabState second_group_tab;
  second_group_tab.kind = "editor";
  second_group_tab.path = "/tmp/project/src/other.cpp";
  second_group_tab.cursor_line = 3;
  second_group_tab.scroll_line = 1;
  PersistedEditorGroupState group_one;
  group_one.active_tab_index = 0;
  group_one.tabs = {second_group_tab};
  session.groups = {group_zero, group_one};
  session.focused_group_index = 1;
  {
    microide::workspace::EditorSplitTree tree;
    tree.InsertLeaf(0, microide::workspace::EditorSplitOrientation::Horizontal, false);
    tree.ResizeDivider(tree.root(), 0, 0.4f);
    session.split_tree = tree.Flatten();
  }
  session.right_pane_visible = true;
  session.right_pane_width = 312.0f;
  session.right_pane_mode = static_cast<std::uint8_t>(microide::workspace::DebugPaneMode::Watch);
  session.right_pane_collapsed_sections = std::uint8_t{0b0101};
  session.notes_expanded_folders = {"Work", "Work/Clients", "General"};
  session.expanded_tree_paths = {"dir_a", "dir_a/sub"};
  session.collapsed_tree_paths = {"dir_b"};
  session.selected_tree_path = "dir_a/sub/leaf.txt";
  session.sidebar_scroll_row = 7;
  session.sidebar_view_id = "git";
  session.dock_expanded = true;
  session.dock_share = 0.625f;
  return session;
}

void TestPersistedStateProjectSessionSkipsOverCapGroupsBeforeDecoding() {
  PersistedProjectSessionState session;
  for (std::size_t i = 0; i < microide::workspace::kMaxEditorGroups; ++i) {
    PersistedEditorGroupState group;
    PersistedEditorTabState tab;
    tab.kind = "editor";
    tab.path = "/tmp/keep.txt";
    group.tabs.push_back(std::move(tab));
    session.groups.push_back(std::move(group));
  }
  PersistedEditorGroupState over_cap_group;
  for (std::size_t i = 0; i < 4097; ++i) {
    PersistedEditorTabState tab;
    tab.kind = "editor";
    tab.path = "/tmp/x" + std::to_string(i) + ".txt";
    over_cap_group.tabs.push_back(std::move(tab));
  }
  session.groups.push_back(std::move(over_cap_group));

  std::vector<std::byte> record;
  Expect(EncodeProjectSessionRecord(session, &record),
         "encoding an over-cap group count should write bytes");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(record, &decoded),
         "a group past the cap must be skipped before decoding, not fail the whole record");
  Expect(decoded.groups.size() == microide::workspace::kMaxEditorGroups,
         "only as many editor groups as the editor area can hold are kept");
}

void TestPersistedStateProjectSessionRepeatedSplitTreeReplaces() {
  const auto session_with_leaves = [](std::size_t leaves) {
    PersistedProjectSessionState session;
    microide::workspace::EditorSplitTree tree;
    for (std::size_t i = 1; i < leaves; ++i) {
      tree.InsertLeaf(i - 1,
                      i % 2 == 0 ? microide::workspace::EditorSplitOrientation::Vertical
                                 : microide::workspace::EditorSplitOrientation::Horizontal,
                      false);
    }
    session.split_tree = tree.Flatten();
    return session;
  };
  const PersistedProjectSessionState full = session_with_leaves(microide::workspace::kMaxEditorGroups);
  const PersistedProjectSessionState pair = session_with_leaves(2);
  Expect(full.split_tree.size() + pair.split_tree.size() > microide::workspace::kMaxEditorSplitNodes,
         "the two trees together should hold more nodes than one session can carry (got " +
             std::to_string(full.split_tree.size()) + " + " + std::to_string(pair.split_tree.size()) + ")");
  std::vector<std::byte> first;
  std::vector<std::byte> second;
  Expect(EncodeProjectSessionRecord(full, &first) && EncodeProjectSessionRecord(pair, &second),
         "both sessions should encode");
  first.insert(first.end(), second.begin(), second.end());
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(first, &decoded), "a repeated split tree should decode");
  Expect(decoded.split_tree.size() == pair.split_tree.size(),
         "the later split-tree record replaces the earlier one, not appends to it");
}

void TestPersistedStateProjectSessionTerminalLayoutRoundTrips() {
  using microide::workspace::TerminalPaneRecord;
  using microide::workspace::TerminalTabRecord;
  PersistedProjectSessionState session;
  session.panel_maximized = true;
  session.terminal_layout.active_tab = 1;
  session.terminal_layout.tabs.push_back(TerminalTabRecord{
      .panes = {TerminalPaneRecord{.cwd = "/work/a", .command = ""},
                TerminalPaneRecord{.cwd = "/work/b",
                                   .command = "htop",
                                   .host = {.epoch = "1730000000-4242-ab", .handle = 17},
                                   .seen_host_screen = 0x1234abcd5678ef01ULL}},
      .weights = {0.3f, 0.7f},
      .active_pane = 1});
  session.terminal_layout.tabs.push_back(
      TerminalTabRecord{.panes = {TerminalPaneRecord{.cwd = "", .command = ""}}, .weights = {1.0f}});
  std::vector<std::byte> record;
  Expect(EncodeProjectSessionRecord(session, &record), "encode");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(record, &decoded), "decode");
  Expect(decoded.panel_maximized, "the maximized panel round-trips");
  const auto& layout = decoded.terminal_layout;
  Expect(layout.active_tab == 1 && layout.tabs.size() == 2, "both tabs and the active one");
  Expect(layout.tabs[0].panes.size() == 2 && layout.tabs[0].panes[1].cwd == "/work/b" &&
             layout.tabs[0].panes[1].command == "htop" && layout.tabs[0].active_pane == 1,
         "panes keep their directory, command and the active pane");
  Expect(layout.tabs[0].weights.size() == 2 && std::fabs(layout.tabs[0].weights[0] - 0.3f) < 1e-6f,
         "the shares round-trip");
  Expect(layout.tabs[0].panes[1].host ==
                 microide::terminal::HostIdentity{.epoch = "1730000000-4242-ab", .handle = 17} &&
             layout.tabs[0].panes[0].host.empty() && layout.tabs[1].panes[0].host.empty(),
         "a host pane keeps its terminal; the others name none");
  Expect(layout.tabs[0].panes[1].seen_host_screen == 0x1234abcd5678ef01ULL &&
             layout.tabs[0].panes[0].seen_host_screen == 0,
         "a host pane keeps the screen it was last seen with");

  PersistedProjectSessionState halves;
  halves.terminal_layout.tabs.push_back(TerminalTabRecord{
      .panes = {TerminalPaneRecord{.cwd = "/h", .host = {.epoch = "", .handle = 9}},
                TerminalPaneRecord{.cwd = "/e", .host = {.epoch = "e", .handle = 0}}}});
  Expect(EncodeProjectSessionRecord(halves, &record), "encode the halves");
  Expect(DecodeProjectSessionRecord(record, &decoded) && decoded.terminal_layout.tabs.size() == 1 &&
             decoded.terminal_layout.tabs[0].panes.size() == 2 &&
             decoded.terminal_layout.tabs[0].panes[0].host.empty() &&
             decoded.terminal_layout.tabs[0].panes[1].host.empty() &&
             decoded.terminal_layout.tabs[0].panes[1].host.epoch.empty(),
         "half identities revive as fresh shells");
  PersistedProjectSessionState long_epoch;
  long_epoch.terminal_layout.tabs.push_back(TerminalTabRecord{
      .panes = {TerminalPaneRecord{.cwd = "/l", .host = {.epoch = std::string(65, 'x'), .handle = 3}}}});
  Expect(EncodeProjectSessionRecord(long_epoch, &record), "encode the long epoch");
  Expect(DecodeProjectSessionRecord(record, &decoded) && decoded.terminal_layout.tabs.size() == 1 &&
             decoded.terminal_layout.tabs[0].panes[0].host.empty() &&
             decoded.terminal_layout.tabs[0].panes[0].host.epoch.empty(),
         "an over-long epoch names no server: a fresh shell, the session kept");

  PersistedProjectSessionState forged;
  TerminalTabRecord wide;
  for (std::size_t i = 0; i < microide::workspace::kMaxTerminalPanes + 3; ++i) {
    wide.panes.push_back(TerminalPaneRecord{.cwd = "/p" + std::to_string(i), .command = ""});
  }
  for (std::size_t i = 0; i < microide::workspace::kMaxRevivedTerminalTabs + 4; ++i) {
    forged.terminal_layout.tabs.push_back(wide);
  }
  Expect(EncodeProjectSessionRecord(forged, &record), "encode the forged layout");
  Expect(DecodeProjectSessionRecord(record, &decoded), "an over-cap layout still decodes");
  Expect(decoded.terminal_layout.tabs.size() == microide::workspace::kMaxRevivedTerminalTabs &&
             decoded.terminal_layout.tabs[0].panes.size() == microide::workspace::kMaxTerminalPanes,
         "but only up to the tab and pane caps");
}

void TestPersistedStateProjectSessionRoundTripsFoldsAndClosedEditors() {
  PersistedProjectSessionState session;
  PersistedEditorGroupState group;
  PersistedEditorTabState tab;
  tab.path = "/work/a.c";
  tab.collapsed_fold_openers = {3, 40, 41};
  group.tabs.push_back(tab);
  session.groups.push_back(group);
  PersistedEditorTabState closed;
  closed.path = "/work/b.c";
  closed.cursor_line = 7;
  closed.scroll_line = 5;
  closed.collapsed_fold_openers = {1};
  session.closed_editors.push_back(closed);
  std::vector<std::byte> record;
  Expect(EncodeProjectSessionRecord(session, &record), "encode");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(record, &decoded), "decode");
  Expect(decoded.groups.size() == 1 && decoded.groups[0].tabs.size() == 1 &&
             decoded.groups[0].tabs[0].collapsed_fold_openers == std::vector<std::size_t>{3, 40, 41},
         "a tab's folds round-trip");
  Expect(decoded.closed_editors.size() == 1 && decoded.closed_editors[0].path == "/work/b.c" &&
             decoded.closed_editors[0].cursor_line == 7 && decoded.closed_editors[0].scroll_line == 5 &&
             decoded.closed_editors[0].collapsed_fold_openers == std::vector<std::size_t>{1},
         "a closed editor round-trips with its view");
}

void TestPersistedStateProjectSessionDecodeHonorsTabCap() {
  PersistedProjectSessionState session;
  PersistedEditorGroupState group;
  for (std::size_t i = 0; i < 4097; ++i) {
    PersistedEditorTabState tab;
    tab.kind = "editor";
    tab.path = "/tmp/f" + std::to_string(i) + ".txt";
    group.tabs.push_back(std::move(tab));
  }
  session.groups = {std::move(group)};

  std::vector<std::byte> record;
  Expect(EncodeProjectSessionRecord(session, &record),
         "encoding an over-cap session should still write bytes");
  PersistedProjectSessionState decoded;
  Expect(!DecodeProjectSessionRecord(record, &decoded),
         "decoding a session with more tabs than the per-group budget must fail closed");
}

void TestPersistedStateProjectSessionRoundTripOmitsChatRegistry() {
  PersistedProjectSessionState session = BuildProjectSessionFixture();
  std::vector<std::byte> session_record;
  Expect(EncodeProjectSessionRecord(session, &session_record),
         "project session encode should succeed");
  PersistedProjectSessionState decoded_session;
  Expect(DecodeProjectSessionRecord(session_record, &decoded_session),
         "project session decode should succeed");
  Expect(!decoded_session.sidebar_visible &&
             std::fabs(decoded_session.sidebar_width - 320.0f) < 0.0001f &&
             decoded_session.focused_group_index == 1,
         "project session top-level fields should round-trip");
  Expect(decoded_session.outgoing_base_choice.kind ==
             microide::workspace::OutgoingBaseChoice::Kind::SpecificRef &&
             decoded_session.outgoing_base_choice.custom_ref == "release/2.0",
         "project session outgoing base choice should round-trip");
  microide::workspace::EditorSplitTree decoded_tree;
  Expect(decoded_tree.Load(decoded_session.split_tree) && decoded_tree.leaf_count() == 2 &&
             decoded_tree.node(decoded_tree.root()).orientation ==
                 microide::workspace::EditorSplitOrientation::Horizontal &&
             std::fabs(decoded_tree.node(decoded_tree.root()).weights[0] - 0.4f) < 0.0001f,
         "project session group split layout should round-trip");
  Expect(decoded_session.groups.size() == 2 &&
             decoded_session.groups[0].tabs.size() == 2 &&
             decoded_session.groups[0].active_tab_index == 1 &&
             decoded_session.groups[0].tabs[0].path == "/tmp/project/src/main.cpp" &&
             decoded_session.groups[0].tabs[0].scroll_line == 8 &&
             decoded_session.groups[0].tabs[1].compare_right_ref == "WORKTREE" &&
             decoded_session.groups[1].tabs.size() == 1 &&
             decoded_session.groups[1].tabs[0].path == "/tmp/project/src/other.cpp",
         "project session groups should round-trip");
  Expect(decoded_session.right_pane_visible &&
             std::fabs(decoded_session.right_pane_width - 312.0f) < 0.0001f &&
             decoded_session.right_pane_mode ==
                 static_cast<std::uint8_t>(microide::workspace::DebugPaneMode::Watch) &&
             decoded_session.right_pane_collapsed_sections == std::uint8_t{0b0101},
         "project session right-pane fields should round-trip");
  Expect(decoded_session.notes_expanded_folders == std::vector<std::string>{"Work", "Work/Clients", "General"},
         "the Notes place's expanded folders round-trip in order");

  PersistedProjectSessionState legacy = BuildProjectSessionFixture();
  legacy.right_pane_visible = false;
  legacy.right_pane_width = 288.0f;
  legacy.right_pane_mode = 0;
  legacy.right_pane_collapsed_sections.reset();
  legacy.notes_expanded_folders.clear();
  std::vector<std::byte> legacy_record;
  Expect(EncodeProjectSessionRecord(legacy, &legacy_record),
         "legacy project session encode should succeed");
  PersistedProjectSessionState decoded_legacy;
  Expect(DecodeProjectSessionRecord(legacy_record, &decoded_legacy),
         "legacy project session decode should succeed");
  Expect(!decoded_legacy.right_pane_visible &&
             decoded_legacy.right_pane_mode == 0,
         "absent right-pane tags decode to defaults");
  Expect(!decoded_legacy.right_pane_collapsed_sections.has_value(),
         "a session written before the sections existed says nothing about which are collapsed");
  Expect(decoded_legacy.notes_expanded_folders.empty(),
         "a session written before notes folders existed expands no folder");
  std::size_t offset = 0;
  bool saw_chat_registry = false;
  while (offset < session_record.size()) {
    microide::persistence::TaggedRecordView record;
    Expect(microide::persistence::ReadTaggedRecord(session_record, &offset, &record),
           "project session stream should decode");
    if (record.tag == 7) {
      saw_chat_registry = true;
    }
  }
  Expect(!saw_chat_registry, "project session writer should omit legacy chat registry");

  PersistedWorkspaceSessionState workspace{
      .project_roots = {"/tmp/project-a", "/tmp/project-b"},
      .active_project_index = 1,
  };
  std::vector<std::byte> workspace_record;
  Expect(EncodeWorkspaceSessionRecord(workspace, &workspace_record),
         "workspace session encode should succeed");
  PersistedWorkspaceSessionState decoded_workspace;
  Expect(DecodeWorkspaceSessionRecord(workspace_record, &decoded_workspace),
         "workspace session decode should succeed");
  Expect(decoded_workspace.project_roots.size() == 2 &&
             decoded_workspace.project_roots[1] == "/tmp/project-b" &&
             decoded_workspace.active_project_index == 1,
         "workspace session should round-trip");

  PersistedWorkspaceSessionState dup{
      .project_roots = {"/tmp/p", "/tmp/p", "/tmp/./p", "/tmp/q"},
      .active_project_index = 0,
  };
  std::vector<std::byte> dup_record;
  Expect(EncodeWorkspaceSessionRecord(dup, &dup_record), "dup encode should succeed");
  PersistedWorkspaceSessionState decoded_dup;
  Expect(DecodeWorkspaceSessionRecord(dup_record, &decoded_dup), "dup decode should succeed");
  Expect(decoded_dup.project_roots.size() == 2,
         "duplicate/equivalent roots collapse to unique entries at decode");

  PersistedWorkspaceSessionState host_view{
      .project_roots = {"/tmp/p"},
      .host_view_collapsed = {"group:processes", "@dev@box:2222", "@dev@other group:terminals"},
  };
  std::vector<std::byte> host_view_record;
  Expect(EncodeWorkspaceSessionRecord(host_view, &host_view_record), "host view encode");
  PersistedWorkspaceSessionState decoded_host_view;
  Expect(DecodeWorkspaceSessionRecord(host_view_record, &decoded_host_view), "host view decode");
  Expect(decoded_host_view.host_view_collapsed == host_view.host_view_collapsed,
         "the collapsed Host view groups round-trip, in order");
}

void TestPersistedStateWorkspaceSessionProjectIds() {
  using microide::project::ProjectId;
  const ProjectId local = ProjectId::ForLocal("/tmp/project-a");
  const ProjectId remote = ProjectId::ForRemote("dev@box:2222", "/home/dev/repo");
  PersistedWorkspaceSessionState session{
      .projects = {local, remote},
      .project_roots = {"/tmp/project-a", remote.IoRoot()},
      .active_project_index = 1,
  };
  std::vector<std::byte> record;
  Expect(EncodeWorkspaceSessionRecord(session, &record), "encode");
  PersistedWorkspaceSessionState decoded;
  Expect(DecodeWorkspaceSessionRecord(record, &decoded), "decode");
  Expect(decoded.projects.size() == 2 && decoded.projects[0] == local && decoded.projects[1] == remote &&
             decoded.active_project_index == 1,
         "the identities round-trip, remote host and root included");
  Expect(decoded.project_roots.size() == 2 && decoded.project_roots[1] == remote.IoRoot(),
         "and the legacy roots are written beside them, in the same order");

  std::vector<std::filesystem::path> legacy_view;
  std::size_t offset = 0;
  while (offset < record.size()) {
    microide::persistence::TaggedRecordView view;
    Expect(microide::persistence::ReadTaggedRecord(record, &offset, &view), "the stream frames");
    if (view.tag == 2) {
      microide::persistence::PrimitiveReader reader(view.payload);
      std::filesystem::path root;
      Expect(reader.ReadPath(&root), "a root path");
      legacy_view.push_back(root);
    }
  }
  Expect(legacy_view == decoded.project_roots, "an older build restores the same projects by path");

  PersistedWorkspaceSessionState legacy{.project_roots = {"/tmp/old-a", "/tmp/old-b"}};
  std::vector<std::byte> legacy_record;
  Expect(EncodeWorkspaceSessionRecord(legacy, &legacy_record), "legacy encode");
  PersistedWorkspaceSessionState decoded_legacy;
  Expect(DecodeWorkspaceSessionRecord(legacy_record, &decoded_legacy), "legacy decode");
  Expect(decoded_legacy.projects.empty() && decoded_legacy.project_roots.size() == 2,
         "a legacy file decodes to its roots alone");

  PersistedWorkspaceSessionState bad{
      .projects = {ProjectId::ForRemote("box", "relative/root"), local, local}};
  std::vector<std::byte> bad_record;
  Expect(EncodeWorkspaceSessionRecord(bad, &bad_record), "bad encode");
  PersistedWorkspaceSessionState decoded_bad;
  Expect(DecodeWorkspaceSessionRecord(bad_record, &decoded_bad), "a bad entry does not fail the file");
  Expect(decoded_bad.projects.size() == 1 && decoded_bad.projects[0] == local,
         "the unusable id is dropped and the duplicate collapsed");
}

void TestPersistedStateMruProjectIds() {
  using microide::project::ProjectId;
  const ProjectId remote = ProjectId::ForRemote("box", "/srv/app");
  PersistedMruState mru{
      .recent_projects = {remote, ProjectId::ForLocal("/home/u/proj")},
      .recent_project_roots = {remote.IoRoot(), "/home/u/proj"},
  };
  std::vector<std::byte> encoded;
  Expect(EncodeMruRecord(mru, &encoded), "encode");
  PersistedMruState decoded;
  Expect(DecodeMruRecord(encoded, &decoded), "decode");
  Expect(decoded.recent_projects == mru.recent_projects && decoded.recent_project_roots == mru.recent_project_roots,
         "recent project identities and their legacy roots round-trip");
}

void TestPersistedStateProjectSessionRoundTripsTreeState() {
  PersistedProjectSessionState session = BuildProjectSessionFixture();
  std::vector<std::byte> record;
  Expect(EncodeProjectSessionRecord(session, &record),
         "project session encode should succeed");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(record, &decoded),
         "project session decode should succeed");
  Expect(decoded.expanded_tree_paths.size() == 2 &&
             decoded.expanded_tree_paths[0] == "dir_a" &&
             decoded.expanded_tree_paths[1] == "dir_a/sub",
         "expanded tree paths should round-trip in order");
  Expect(decoded.collapsed_tree_paths.size() == 1 &&
             decoded.collapsed_tree_paths[0] == "dir_b",
         "collapsed tree paths should round-trip");
  Expect(decoded.selected_tree_path == "dir_a/sub/leaf.txt" &&
             decoded.sidebar_scroll_row == 7 && decoded.sidebar_view_id == "git" && decoded.dock_expanded &&
             decoded.dock_share == 0.625f,
         "selected node, sidebar scroll, and active view should round-trip");

  PersistedProjectSessionState legacy = BuildProjectSessionFixture();
  legacy.expanded_tree_paths.clear();
  legacy.collapsed_tree_paths.clear();
  legacy.selected_tree_path.clear();
  legacy.sidebar_scroll_row = 0;
  legacy.sidebar_view_id.clear();
  std::vector<std::byte> legacy_record;
  Expect(EncodeProjectSessionRecord(legacy, &legacy_record),
         "legacy project session encode should succeed");
  PersistedProjectSessionState decoded_legacy;
  Expect(DecodeProjectSessionRecord(legacy_record, &decoded_legacy),
         "legacy project session decode should succeed");
  Expect(decoded_legacy.expanded_tree_paths.empty() &&
             decoded_legacy.collapsed_tree_paths.empty() &&
             decoded_legacy.selected_tree_path.empty() &&
             decoded_legacy.sidebar_scroll_row == 0 &&
             decoded_legacy.sidebar_view_id.empty(),
         "absent tree/sidebar tags decode to defaults");
}

void TestPersistedStateProjectSessionRoundTripsRandomContent() {
  std::uint64_t state = 0x9e3779b97f4a7c15ULL;
  const auto next = [&](std::size_t bound) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return bound == 0 ? 0 : static_cast<std::size_t>(state % bound);
  };
  static constexpr const char* kAtoms[] = {"a", "Z", "0", " ", "\n", "\t", "\r", "=", ":", "\"",
                                           "\\", "é", "中", "😀", "\x01", "\x7f", "x.y", "/", ""};
  const auto random_string = [&](std::size_t max_atoms) {
    std::string out;
    const std::size_t atoms = next(max_atoms + 1);
    for (std::size_t i = 0; i < atoms; ++i) {
      out += kAtoms[next(std::size(kAtoms))];
    }
    if (next(8) == 0) {
      out.push_back('\0');
      out += "after";
    }
    if (next(16) == 0) {
      out.append(3000, 'w');
    }
    return out;
  };
  const auto random_size = [&]() -> std::size_t {
    switch (next(4)) {
      case 0: return 0;
      case 1: return next(100);
      case 2: return next(1u << 20);
      default: return std::numeric_limits<std::uint32_t>::max() - next(3);
    }
  };
  const auto random_float = [&]() { return static_cast<float>(next(100000)) / 7.0f; };
  const auto random_lines = [&](std::size_t max_lines) {
    std::vector<std::string> lines;
    const std::size_t count = next(max_lines + 1);
    for (std::size_t i = 0; i < count; ++i) {
      lines.push_back(random_string(5));
    }
    return lines;
  };
  const auto same_tab = [](const PersistedEditorTabState& a, const PersistedEditorTabState& b) {
    return a.kind == b.kind && a.path == b.path && a.cursor_line == b.cursor_line &&
           a.cursor_column == b.cursor_column && a.scroll_line == b.scroll_line &&
           a.horizontal_scroll == b.horizontal_scroll && a.dirty_snapshot == b.dirty_snapshot &&
           a.line_ending == b.line_ending && a.buffer.ToLines() == b.buffer.ToLines() &&
           a.compare_path == b.compare_path && a.compare_left_path == b.compare_left_path &&
           a.compare_right_path == b.compare_right_path &&
           a.compare_commit_hash == b.compare_commit_hash &&
           a.compare_commit_short_hash == b.compare_commit_short_hash &&
           a.compare_right_ref == b.compare_right_ref &&
           a.compare_right_label == b.compare_right_label &&
           a.compare_selected_row == b.compare_selected_row &&
           a.compare_scroll_row == b.compare_scroll_row &&
           a.compare_horizontal_scroll == b.compare_horizontal_scroll &&
           a.compare_divider_fraction == b.compare_divider_fraction &&
           a.compare_review_mode == b.compare_review_mode &&
           a.compare_staging_view == b.compare_staging_view &&
           a.compare_review_kind == b.compare_review_kind &&
           a.utf8_bom == b.utf8_bom && a.disk_baseline == b.disk_baseline &&
           a.merge_base_path == b.merge_base_path &&
           a.merge_incoming_path == b.merge_incoming_path &&
           a.merge_current_path == b.merge_current_path &&
           a.merge_output_path == b.merge_output_path &&
           a.merge_selected_hunk == b.merge_selected_hunk &&
           a.merge_scroll_row == b.merge_scroll_row &&
           a.merge_horizontal_scroll == b.merge_horizontal_scroll &&
           a.merge_left_divider_fraction == b.merge_left_divider_fraction &&
           a.merge_right_divider_fraction == b.merge_right_divider_fraction &&
           a.merge_hunk_choices == b.merge_hunk_choices &&
           a.merge_conflict_spans.size() == b.merge_conflict_spans.size() &&
           std::equal(a.merge_conflict_spans.begin(), a.merge_conflict_spans.end(), b.merge_conflict_spans.begin(),
                      [](const auto& x, const auto& y) {
                        return x.hunk_index == y.hunk_index && x.start_line == y.start_line &&
                               x.end_line == y.end_line && x.last_choice == y.last_choice && x.valid == y.valid &&
                               x.resolved == y.resolved;
                      });
  };
  const auto dump = [](const std::string& value) {
    std::string out;
    for (unsigned char c : value) {
      if (c < 0x20 || c == 0x7f) {
        out += "\\x" + std::string(1, "0123456789abcdef"[c >> 4]) +
               std::string(1, "0123456789abcdef"[c & 15]);
      } else {
        out.push_back(static_cast<char>(c));
      }
    }
    return out.size() > 200 ? out.substr(0, 200) + "..." : out;
  };

  for (int round = 0; round < 60; ++round) {
    PersistedProjectSessionState session;
    session.sidebar_visible = next(2) == 0;
    session.sidebar_width = random_float();
    session.bottom_panel_height = random_float();
    session.outgoing_base_choice.kind =
        static_cast<microide::workspace::OutgoingBaseChoice::Kind>(next(3));
    session.outgoing_base_choice.custom_ref = random_string(4);
    const std::size_t group_count = 1 + next(4);
    for (std::size_t g = 0; g < group_count; ++g) {
      PersistedEditorGroupState group;
      const std::size_t tab_count = next(5);
      for (std::size_t t = 0; t < tab_count; ++t) {
        PersistedEditorTabState tab;
        switch (next(3)) {
          case 0:
            tab.kind = "editor";
            tab.path = random_string(4);
            tab.cursor_line = random_size();
            tab.cursor_column = random_size();
            tab.scroll_line = random_size();
            tab.horizontal_scroll = random_size();
            tab.dirty_snapshot = next(2) == 0;
            tab.utf8_bom = next(2) == 0;
            tab.line_ending = next(2) == 0 ? microide::util::LineEnding::LF
                                           : microide::util::LineEnding::CRLF;
            if (tab.dirty_snapshot) {
              tab.buffer = microide::editor::DocumentSnapshot::FromLines(random_lines(6));
              if (next(3) != 0) {
                tab.disk_baseline = microide::workspace::PersistedEditorTabState::DiskBaseline{
                    .exists = next(2) == 0, .mtime_ticks = random_size(), .size = random_size()};
                if (next(2) == 0) {
                  tab.disk_baseline->content_hash = random_size();
                  tab.disk_baseline->hash_probe = random_size();
                }
              }
            }
            break;
          case 1:
            tab.kind = "compare";
            tab.compare_path = random_string(4);
            tab.compare_left_path = random_string(4);
            tab.compare_right_path = random_string(4);
            tab.compare_commit_hash = random_string(4);
            tab.compare_commit_short_hash = random_string(2);
            tab.compare_right_ref = random_string(3);
            tab.compare_right_label = random_string(3);
            tab.compare_selected_row = random_size();
            tab.compare_scroll_row = random_size();
            tab.compare_horizontal_scroll = random_size();
            tab.compare_divider_fraction = random_float();
            tab.compare_review_mode = random_string(2);
            tab.compare_staging_view = random_string(2);
            tab.compare_review_kind = random_string(2);
            break;
          default:
            tab.kind = "merge";
            tab.merge_base_path = random_string(4);
            tab.merge_incoming_path = random_string(4);
            tab.merge_current_path = random_string(4);
            tab.merge_output_path = random_string(4);
            tab.merge_selected_hunk = random_size();
            tab.merge_scroll_row = random_size();
            tab.merge_horizontal_scroll = random_size();
            tab.merge_left_divider_fraction = random_float();
            tab.merge_right_divider_fraction = random_float();
            tab.merge_hunk_choices = random_lines(5);
            if (next(2) == 0) {
              tab.dirty_snapshot = true;
              tab.path = tab.merge_output_path;
              tab.buffer = microide::editor::DocumentSnapshot::FromLines(random_lines(6));
              for (std::size_t span = next(4); span > 0; --span) {
                tab.merge_conflict_spans.push_back(microide::workspace::PersistedMergeConflictSpan{
                    .hunk_index = random_size(),
                    .start_line = random_size(),
                    .end_line = random_size(),
                    .last_choice = random_string(3),
                    .valid = next(2) == 0,
                    .resolved = next(2) == 0,
                });
              }
            }
            break;
        }
        group.tabs.push_back(std::move(tab));
      }
      group.active_tab_index = group.tabs.empty() ? 0 : next(group.tabs.size());
      session.groups.push_back(std::move(group));
    }
    session.focused_group_index = next(group_count);
    {
      microide::workspace::EditorSplitTree tree;
      for (std::size_t g = 1; g < group_count; ++g) {
        tree.InsertLeaf(next(g), next(2) == 0 ? microide::workspace::EditorSplitOrientation::Horizontal
                                              : microide::workspace::EditorSplitOrientation::Vertical,
                        next(2) == 0);
      }
      session.split_tree = tree.Flatten();
    }
    session.right_pane_visible = next(2) == 0;
    session.right_pane_width = random_float();
    session.right_pane_mode = static_cast<std::uint8_t>(next(256));
    if (next(2) == 0) {
      session.right_pane_collapsed_sections = static_cast<std::uint8_t>(next(256));
    }
    session.notes_expanded_folders.clear();
    for (std::uint32_t f = next(4); f > 0; --f) {
      session.notes_expanded_folders.push_back("F" + std::to_string(next(1000)) + (next(2) == 0 ? "/sub" : ""));
    }
    session.expanded_tree_paths = random_lines(4);
    session.collapsed_tree_paths = random_lines(4);
    session.selected_tree_path = random_string(4);
    session.sidebar_scroll_row = static_cast<int>(next(1u << 31));
    session.sidebar_view_id = random_string(3);

    std::vector<std::byte> encoded;
    Expect(EncodeProjectSessionRecord(session, &encoded), "the random session encodes");
    PersistedProjectSessionState decoded;
    Expect(DecodeProjectSessionRecord(encoded, &decoded), "the random session decodes");
    std::string mismatch;
    if (decoded.sidebar_visible != session.sidebar_visible) mismatch = "sidebar_visible";
    else if (decoded.sidebar_width != session.sidebar_width) mismatch = "sidebar_width";
    else if (decoded.bottom_panel_height != session.bottom_panel_height) mismatch = "bottom_panel_height";
    else if (decoded.outgoing_base_choice.kind != session.outgoing_base_choice.kind ||
             decoded.outgoing_base_choice.custom_ref != session.outgoing_base_choice.custom_ref)
      mismatch = "outgoing_base_choice " + dump(session.outgoing_base_choice.custom_ref);
    else if (decoded.groups.size() != session.groups.size()) mismatch = "group count";
    else if (decoded.focused_group_index != session.focused_group_index) mismatch = "focused_group_index";
    else if (!(decoded.split_tree == session.split_tree)) mismatch = "split_tree";
    else if (decoded.right_pane_visible != session.right_pane_visible) mismatch = "right_pane_visible";
    else if (decoded.right_pane_width != session.right_pane_width) mismatch = "right_pane_width";
    else if (decoded.right_pane_mode != session.right_pane_mode) mismatch = "right_pane_mode";
    else if (decoded.right_pane_collapsed_sections != session.right_pane_collapsed_sections)
      mismatch = "right_pane_collapsed_sections";
    else if (decoded.notes_expanded_folders != session.notes_expanded_folders)
      mismatch = "notes_expanded_folders";
    else if (decoded.expanded_tree_paths != session.expanded_tree_paths) mismatch = "expanded_tree_paths";
    else if (decoded.collapsed_tree_paths != session.collapsed_tree_paths) mismatch = "collapsed_tree_paths";
    else if (decoded.selected_tree_path != session.selected_tree_path)
      mismatch = "selected_tree_path " + dump(session.selected_tree_path);
    else if (decoded.sidebar_scroll_row != session.sidebar_scroll_row) mismatch = "sidebar_scroll_row";
    else if (decoded.sidebar_view_id != session.sidebar_view_id)
      mismatch = "sidebar_view_id " + dump(session.sidebar_view_id);
    for (std::size_t g = 0; mismatch.empty() && g < session.groups.size(); ++g) {
      const auto& expected = session.groups[g];
      const auto& actual = decoded.groups[g];
      if (actual.active_tab_index != expected.active_tab_index) {
        mismatch = "group " + std::to_string(g) + " active_tab_index";
      } else if (actual.tabs.size() != expected.tabs.size()) {
        mismatch = "group " + std::to_string(g) + " tab count";
      }
      for (std::size_t t = 0; mismatch.empty() && t < expected.tabs.size(); ++t) {
        if (!same_tab(actual.tabs[t], expected.tabs[t])) {
          mismatch = "group " + std::to_string(g) + " tab " + std::to_string(t) + " (" +
                     expected.tabs[t].kind + ", path " + dump(expected.tabs[t].path.string()) +
                     ")";
        }
      }
    }
    if (!mismatch.empty()) {
      Expect(false, "round " + std::to_string(round) + ": " + mismatch + " did not round-trip");
      return;
    }
  }
}

void TestPersistedStateCompareTabReviewFieldsRoundTrip() {
  using microide::compare::CompareReviewMode;
  using microide::compare::WorkingTreeStagingView;
  using microide::workspace::CompareTabState;

  const auto rebuild_compare = [](const PersistedEditorTabState& tab) {
    CompareTabState compare_state;
    if (!tab.compare_review_mode.empty()) {
      if (tab.compare_review_mode == "commit") {
        compare_state.review_mode = CompareReviewMode::Commit;
      } else if (tab.compare_review_mode == "branch") {
        compare_state.review_mode = CompareReviewMode::Branch;
      } else if (tab.compare_review_mode == "conflict") {
        compare_state.review_mode = CompareReviewMode::Conflict;
      } else {
        compare_state.review_mode = CompareReviewMode::WorkingTree;
      }
    }
    if (!tab.compare_staging_view.empty()) {
      if (tab.compare_staging_view == "staged") {
        compare_state.staging_view = WorkingTreeStagingView::Staged;
      } else if (tab.compare_staging_view == "unstaged") {
        compare_state.staging_view = WorkingTreeStagingView::Unstaged;
      } else {
        compare_state.staging_view = WorkingTreeStagingView::Combined;
      }
    }
    return compare_state;
  };

  PersistedEditorTabState compare_tab;
  compare_tab.kind = "compare";
  compare_tab.compare_path = "/tmp/project/src/compare.txt";
  compare_tab.compare_left_path = "/tmp/project/src/compare.txt";
  compare_tab.compare_right_path = "/tmp/project/src/compare.txt";
  compare_tab.compare_commit_hash = "abcdef123456";
  compare_tab.compare_commit_short_hash = "abcdef1";
  compare_tab.compare_right_ref = "WORKTREE";
  compare_tab.compare_review_mode = "commit";
  compare_tab.compare_staging_view = "staged";
  compare_tab.compare_review_kind = "checkpoint";

  PersistedEditorGroupState group;
  group.active_tab_index = 0;
  group.tabs = {compare_tab};
  PersistedProjectSessionState session;
  session.groups = {group};

  std::vector<std::byte> record;
  Expect(EncodeProjectSessionRecord(session, &record),
         "compare-review session encode should succeed");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(record, &decoded),
         "compare-review session decode should succeed");
  Expect(decoded.groups.size() == 1 && decoded.groups[0].tabs.size() == 1,
         "compare-review session should round-trip a single compare tab");

  const PersistedEditorTabState& decoded_tab = decoded.groups[0].tabs[0];
  Expect(decoded_tab.compare_review_mode == "commit",
         "decoded persisted tab should preserve compare_review_mode");
  Expect(decoded_tab.compare_staging_view == "staged",
         "decoded persisted tab should preserve compare_staging_view");
  Expect(decoded_tab.compare_review_kind == "checkpoint" &&
             microide::compare::ParseReviewKind(decoded_tab.compare_review_kind) ==
                 microide::compare::ReviewKind::Checkpoint,
         "the review that opened the tab survives the session: " + decoded_tab.compare_review_kind);

  const CompareTabState rebuilt = rebuild_compare(decoded_tab);
  Expect(rebuilt.review_mode == CompareReviewMode::Commit,
         "rebuilt CompareTabState should preserve the commit review mode");
  Expect(rebuilt.staging_view == WorkingTreeStagingView::Staged,
         "rebuilt CompareTabState should preserve the staged staging view");

  PersistedEditorTabState legacy_tab = compare_tab;
  legacy_tab.compare_review_mode.clear();
  legacy_tab.compare_staging_view.clear();
  legacy_tab.compare_review_kind.clear();
  PersistedEditorGroupState legacy_group;
  legacy_group.tabs = {legacy_tab};
  PersistedProjectSessionState legacy_session;
  legacy_session.groups = {legacy_group};
  std::vector<std::byte> legacy_record;
  Expect(EncodeProjectSessionRecord(legacy_session, &legacy_record),
         "legacy compare session (no review tags) should encode");
  PersistedProjectSessionState decoded_legacy;
  Expect(DecodeProjectSessionRecord(legacy_record, &decoded_legacy),
         "legacy compare session should decode");
  const PersistedEditorTabState& decoded_legacy_tab = decoded_legacy.groups[0].tabs[0];
  Expect(decoded_legacy_tab.compare_review_mode.empty() &&
             decoded_legacy_tab.compare_staging_view.empty() &&
             microide::compare::ParseReviewKind(decoded_legacy_tab.compare_review_kind) ==
                 microide::compare::ReviewKind::None,
         "absent review/staging tags decode to empty strings");
  const CompareTabState rebuilt_legacy = rebuild_compare(decoded_legacy_tab);
  Expect(rebuilt_legacy.review_mode == CompareReviewMode::WorkingTree &&
             rebuilt_legacy.staging_view == WorkingTreeStagingView::Combined,
         "a legacy record rebuilds to the default WorkingTree/Combined lens");
}

void TestPersistedStateProjectSessionAcceptsLegacyChatRegistryTag() {
  PersistedProjectSessionState session = BuildProjectSessionFixture();
  std::vector<std::byte> encoded;
  Expect(EncodeProjectSessionRecord(session, &encoded), "project session encode should succeed");

  std::vector<std::byte> legacy_chat_payload{std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
  Expect(microide::persistence::AppendTaggedRecord(7, legacy_chat_payload, &encoded),
         "legacy chat payload should append");

  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(encoded, &decoded),
         "project session decode should ignore legacy chat records");
  Expect(decoded.groups.size() == session.groups.size(),
         "legacy chat records should not alter group state");
}

void TestPersistedStateRecordAReviewTargetSavedWithAMergeBaseStillLoads() {
  const auto field = [](std::uint16_t tag, const auto& write, std::vector<std::byte>* out) {
    std::vector<std::byte> payload;
    microide::persistence::PrimitiveWriter writer(&payload);
    return write(writer) && microide::persistence::AppendTaggedRecord(tag, payload, out);
  };
  std::vector<std::byte> target;
  Expect(field(1, [](auto& w) { return w.WritePath(std::filesystem::path("/repo")); }, &target) &&
             field(2, [](auto& w) { return w.WriteString("main"); }, &target) &&
             field(3, [](auto& w) { return w.WriteString("WORKTREE"); }, &target) &&
             field(4, [](auto& w) { return w.WriteString("refs/heads/main"); }, &target) &&
             field(6, [](auto& w) { return w.WriteI64(20); }, &target),
         "an old review target, merge base included, is written");
  std::vector<std::byte> review_state;
  Expect(microide::persistence::AppendTaggedRecord(1, target, &review_state), "the target goes in the review state");
  std::vector<std::byte> config;
  Expect(EncodeProjectConfigRecord(PersistedProjectConfigState{}, &config) &&
             microide::persistence::AppendTaggedRecord(10, review_state, &config),
         "the state goes in a project config");

  PersistedProjectConfigState decoded;
  Expect(DecodeProjectConfigRecord(config, &decoded), "the old record decodes");
  Expect(decoded.branch_review.targets.size() == 1 && decoded.branch_review.targets[0].base_commit == "main" &&
             decoded.branch_review.targets[0].head_commit == "WORKTREE" &&
             decoded.branch_review.targets[0].last_accessed_unix_ms == 20,
         "its target keeps its refs and time; the merge base is no part of it any more");
}

void TestPersistedStateRecordAReviewCommentKeepsItsSentStamp() {
  PersistedProjectConfigState config;
  microide::workspace::PersistedBranchReviewTarget target;
  target.repository_root = "/repo";
  target.base_commit = "main";
  target.head_commit = "HEAD";
  target.notes.push_back(microide::workspace::PersistedBranchReviewNote{
      .scope = "file", .path = "a.cpp", .text = "sent one", .updated_at_unix_ms = 10, .sent_at_unix_ms = 42});
  target.notes.push_back(microide::workspace::PersistedBranchReviewNote{
      .scope = "file", .path = "b.cpp", .text = "unsent one", .updated_at_unix_ms = 11});
  config.branch_review.targets.push_back(target);
  std::vector<std::byte> encoded;
  Expect(EncodeProjectConfigRecord(config, &encoded), "a config with two comments encodes");
  PersistedProjectConfigState decoded;
  Expect(DecodeProjectConfigRecord(encoded, &decoded) && decoded.branch_review.targets.size() == 1 &&
             decoded.branch_review.targets[0].notes.size() == 2,
         "and decodes");
  if (decoded.branch_review.targets.size() == 1 && decoded.branch_review.targets[0].notes.size() == 2) {
    const auto& notes = decoded.branch_review.targets[0].notes;
    Expect(notes[0].sent_at_unix_ms == 42 && notes[1].sent_at_unix_ms == 0,
           "a sent comment keeps its stamp and an unsent one has none");
  }
}

void TestPersistedStateRecordDecodersSkipUnknownTags() {
  PersistedUserConfigState user{
      .ui_scale = 1.25f,
      .settings = {{"theme", "day"}},
      .disabled_keybinding_ids = {},
      .disabled_plugin_ids = {},
  };
  std::vector<std::byte> encoded;
  Expect(EncodeUserConfigRecord(user, &encoded), "user encode should succeed");

  std::vector<std::byte> unknown_payload;
  microide::persistence::PrimitiveWriter unknown_writer(&unknown_payload);
  Expect(unknown_writer.WriteString("unknown"), "unknown payload write should succeed");
  Expect(microide::persistence::AppendTaggedRecord(65000, unknown_payload, &encoded),
         "appending unknown tag should succeed");

  PersistedUserConfigState decoded;
  Expect(DecodeUserConfigRecord(encoded, &decoded),
         "user decode should skip unknown tags");
  Expect(std::fabs(decoded.ui_scale - 1.25f) < 0.0001f &&
             decoded.settings.size() == 1 && decoded.settings[0].second == "day",
         "known fields should remain intact when unknown tags are present");
}

void TestPersistedStateProjectSessionDefaultsMissingOutgoingBaseChoiceToAuto() {
  std::vector<std::byte> encoded;
  std::vector<std::byte> payload;
  microide::persistence::PrimitiveWriter writer(&payload);
  Expect(writer.WriteU32(2), "project session schema payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(1, payload, &encoded),
         "project session schema tag should append");

  payload.clear();
  writer = microide::persistence::PrimitiveWriter(&payload);
  Expect(writer.WriteBool(true), "project session sidebar-visible payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(2, payload, &encoded),
         "project session sidebar-visible tag should append");

  payload.clear();
  writer = microide::persistence::PrimitiveWriter(&payload);
  Expect(writer.WriteF32(288.0f), "project session sidebar-width payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(3, payload, &encoded),
         "project session sidebar-width tag should append");

  payload.clear();
  writer = microide::persistence::PrimitiveWriter(&payload);
  Expect(writer.WriteF32(184.0f), "project session bottom-panel-height payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(4, payload, &encoded),
         "project session bottom-panel-height tag should append");

  payload.clear();
  writer = microide::persistence::PrimitiveWriter(&payload);
  Expect(writer.WriteU32(0), "project session active-tab payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(5, payload, &encoded),
         "project session active-tab tag should append");

  std::vector<std::byte> legacy_chat_payload{std::byte{0xAA}, std::byte{0xBB}};
  Expect(microide::persistence::AppendTaggedRecord(7, legacy_chat_payload, &encoded),
         "project session chat-registry tag should append");

  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(encoded, &decoded),
         "project session decoder should accept records without outgoing base fields");
  Expect(decoded.outgoing_base_choice.kind ==
             microide::workspace::OutgoingBaseChoice::Kind::Auto &&
             decoded.outgoing_base_choice.custom_ref.empty(),
         "missing outgoing base fields should default to Auto");
}

void TestPersistedStateDebugStateRoundTrip() {
  PersistedDebugState state;
  PersistedFileBreakpoints file_a;
  file_a.path = "/proj/main.py";
  file_a.breakpoints.push_back(PersistedBreakpoint{.line = 4, .enabled = true});
  file_a.breakpoints.push_back(
      PersistedBreakpoint{.line = 9, .enabled = false, .condition = std::string("x > 5")});
  PersistedFileBreakpoints file_b;
  file_b.path = "/proj/util.py";
  file_b.breakpoints.push_back(
      PersistedBreakpoint{.line = 1, .log_message = std::string("hit {x}")});
  state.files.push_back(std::move(file_a));
  state.files.push_back(std::move(file_b));
  state.launch_configs.push_back(PersistedLaunchConfig{
      .name = "Debug main",
      .type = "debugpy",
      .request = "launch",
      .arguments_json = R"({"program":"main.py","stopOnEntry":true})",
  });
  state.selected_launch_config_index = 0;
  state.watch_expressions = {"i", "arr[i]", "node->next"};
  state.enabled_exception_filters = {"raised", "uncaught"};
  state.exception_filters_seeded = true;
  state.function_breakpoints.push_back(PersistedFunctionBreakpoint{.name = "main"});
  state.function_breakpoints.push_back(PersistedFunctionBreakpoint{
      .name = "compute", .enabled = false, .condition = std::string("n > 0")});
  state.exception_filter_conditions = {{"throw", "x == 2"}};

  std::vector<std::byte> encoded;
  Expect(EncodeDebugStateRecord(state, &encoded), "debug state should encode");

  PersistedDebugState decoded;
  Expect(DecodeDebugStateRecord(encoded, &decoded), "debug state should decode");
  Expect(decoded.function_breakpoints.size() == 2 &&
             decoded.function_breakpoints[0].name == "main" &&
             decoded.function_breakpoints[1].name == "compute" &&
             decoded.function_breakpoints[1].enabled == false &&
             decoded.function_breakpoints[1].condition.has_value() &&
             *decoded.function_breakpoints[1].condition == "n > 0",
         "function breakpoints round-trip in order with their fields");
  Expect(decoded.exception_filter_conditions.size() == 1 &&
             decoded.exception_filter_conditions.at("throw") == "x == 2",
         "per-filter exception conditions round-trip");
  Expect(decoded.watch_expressions.size() == 3 && decoded.watch_expressions[0] == "i" &&
             decoded.watch_expressions[2] == "node->next",
         "watch expressions round-trip in order");
  Expect(decoded.enabled_exception_filters.size() == 2 &&
             decoded.enabled_exception_filters[0] == "raised" &&
             decoded.enabled_exception_filters[1] == "uncaught",
         "enabled exception filters round-trip in order (Phase 7)");
  Expect(decoded.exception_filters_seeded, "the seeded flag round-trips (Phase 7)");
  Expect(decoded.files.size() == 2, "two breakpoint files should round-trip");
  Expect(decoded.files[0].path == std::filesystem::path("/proj/main.py"), "file path round-trips");
  Expect(decoded.files[0].breakpoints.size() == 2, "two breakpoints on first file");
  Expect(decoded.files[0].breakpoints[1].line == 9 &&
             decoded.files[0].breakpoints[1].enabled == false &&
             decoded.files[0].breakpoints[1].condition.has_value() &&
             *decoded.files[0].breakpoints[1].condition == "x > 5",
         "conditional breakpoint round-trips");
  Expect(decoded.files[1].breakpoints[0].log_message.has_value() &&
             *decoded.files[1].breakpoints[0].log_message == "hit {x}",
         "logpoint message round-trips");
  Expect(decoded.launch_configs.size() == 1 && decoded.launch_configs[0].type == "debugpy" &&
             decoded.launch_configs[0].arguments_json ==
                 R"({"program":"main.py","stopOnEntry":true})",
         "launch config round-trips with verbatim arguments json");
  Expect(decoded.selected_launch_config_index == 0, "selected index round-trips");
}

void TestPersistedStateDebugStateBackwardCompatNoWatch() {
  PersistedDebugState state;
  PersistedFileBreakpoints file;
  file.path = "/proj/legacy.py";
  file.breakpoints.push_back(PersistedBreakpoint{.line = 3, .enabled = true});
  state.files.push_back(std::move(file));
  state.selected_launch_config_index = 2;

  std::vector<std::byte> encoded;
  Expect(EncodeDebugStateRecord(state, &encoded), "legacy-shaped debug state should encode");

  PersistedDebugState decoded;
  Expect(DecodeDebugStateRecord(encoded, &decoded), "a record without watch tags should decode");
  Expect(decoded.watch_expressions.empty(), "missing watch tags default to an empty list");
  Expect(decoded.enabled_exception_filters.empty() && !decoded.exception_filters_seeded,
         "missing exception-filter tags default to empty/unseeded (Phase 7 additive)");
  Expect(decoded.files.size() == 1 && decoded.files[0].breakpoints.size() == 1 &&
             decoded.files[0].breakpoints[0].line == 3,
         "breakpoints survive a watch-free record");
  Expect(decoded.selected_launch_config_index == 2, "selected index survives a watch-free record");
}

void TestPersistedStateDebugStateSpecialCharacters() {
  PersistedDebugState state;
  PersistedFileBreakpoints file;
  file.path = "/proj/π/main.py";
  file.breakpoints.push_back(PersistedBreakpoint{
      .line = 7,
      .enabled = true,
      .condition = std::string("s == \"a\\tb\" && n > 0\nx"),
      .log_message = std::string("héllo {x}\nline2"),
  });
  state.files.push_back(std::move(file));
  state.watch_expressions = {"\"quoted\"", "a\nb", "ünïcödé", "tab\tsep", ""};

  std::vector<std::byte> encoded;
  Expect(EncodeDebugStateRecord(state, &encoded), "special-character debug state should encode");

  PersistedDebugState decoded;
  Expect(DecodeDebugStateRecord(encoded, &decoded), "special-character debug state should decode");
  Expect(decoded.watch_expressions.size() == 5 && decoded.watch_expressions[0] == "\"quoted\"" &&
             decoded.watch_expressions[1] == "a\nb" && decoded.watch_expressions[2] == "ünïcödé" &&
             decoded.watch_expressions[3] == "tab\tsep" && decoded.watch_expressions[4].empty(),
         "watch expressions round-trip special characters verbatim");
  Expect(decoded.files.size() == 1 &&
             decoded.files[0].path == std::filesystem::path("/proj/π/main.py"),
         "a non-ASCII path round-trips");
  const auto& bp = decoded.files[0].breakpoints[0];
  Expect(bp.condition.has_value() && *bp.condition == "s == \"a\\tb\" && n > 0\nx",
         "a condition with quotes/tab/newline round-trips verbatim");
  Expect(bp.log_message.has_value() && *bp.log_message == "héllo {x}\nline2",
         "a log message with unicode + newline round-trips verbatim");
}

void TestPersistedStateDebugStateRequiresSchema() {
  std::vector<std::byte> body;
  PersistedDebugState empty;
  PersistedDebugState decoded;
  Expect(!DecodeDebugStateRecord(std::span<const std::byte>(body), &decoded),
         "empty body (no schema tag) should fail to decode");
}

void TestPersistedStateDebugStateEnforcesDecodeCaps() {
  PersistedDebugState state;
  state.selected_launch_config_index = 0;
  for (int i = 0; i < 5000; ++i) {
    state.watch_expressions.push_back("w");
  }
  std::vector<std::byte> encoded;
  Expect(EncodeDebugStateRecord(state, &encoded),
         "an over-cap debug record should still encode (writer is uncapped)");
  PersistedDebugState decoded;
  Expect(!DecodeDebugStateRecord(encoded, &decoded),
         "a record exceeding the per-section watch cap should fail to decode");

  PersistedDebugState at_cap;
  at_cap.selected_launch_config_index = 0;
  for (int i = 0; i < 4096; ++i) {
    at_cap.watch_expressions.push_back("w");
  }
  std::vector<std::byte> at_cap_encoded;
  Expect(EncodeDebugStateRecord(at_cap, &at_cap_encoded), "at-cap debug record should encode");
  PersistedDebugState at_cap_decoded;
  Expect(DecodeDebugStateRecord(at_cap_encoded, &at_cap_decoded),
         "a record at the per-section cap should still decode cleanly");
  Expect(at_cap_decoded.watch_expressions.size() == 4096,
         "at-cap watch expressions should all decode");
}

}

void TestPersistedStateRejectsAdversarialLengthWithoutOom() {
  using microide::persistence::PrimitiveReader;

  const std::vector<std::byte> bytes = {std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF},
                                        std::byte{0xFF}};
  PrimitiveReader reader(bytes);
  std::vector<std::uint8_t> values;
  const bool ok = reader.ReadVector(&values, [](PrimitiveReader& r, std::uint8_t* item) {
    bool value = false;
    if (!r.ReadBool(&value)) {
      return false;
    }
    *item = value ? 1 : 0;
    return true;
  });
  Expect(!ok, "ReadVector should fail cleanly on a huge count with no element bytes");
  Expect(values.empty(), "ReadVector should not have populated values");
}

void TestPersistedStateMruRecordRoundTrip() {
  PersistedMruState mru{
      .recent_project_roots = {"/home/u/proj-a", "/home/u/proj-b"},
      .recent_files = {{"/home/u/proj-a/src/main.cpp", "/home/u/proj-a"},
                       {"/home/u/proj-b/README.md", "/home/u/proj-b"}},
  };
  std::vector<std::byte> encoded;
  Expect(EncodeMruRecord(mru, &encoded), "mru record encode should succeed");
  PersistedMruState decoded;
  Expect(DecodeMruRecord(encoded, &decoded), "mru record decode should succeed");
  Expect(decoded.recent_project_roots.size() == 2 &&
             decoded.recent_project_roots[0] == std::filesystem::path("/home/u/proj-a"),
         "mru project roots should round-trip in order");
  Expect(decoded.recent_files.size() == 2 &&
             decoded.recent_files[1].path == std::filesystem::path("/home/u/proj-b/README.md") &&
             decoded.recent_files[1].project_root == std::filesystem::path("/home/u/proj-b"),
         "mru recent files should round-trip with their project root");
}

void TestPersistedStateMruRecordEnforcesCaps() {
  using microide::workspace::RecentsService;
  PersistedMruState mru;
  const std::size_t project_overflow = RecentsService::MaxProjects() * 4;
  const std::size_t file_overflow = RecentsService::MaxFiles() * 4;
  for (std::size_t i = 0; i < project_overflow; ++i) {
    mru.recent_project_roots.push_back(std::filesystem::path("/home/u/proj") /
                                       std::to_string(i));
  }
  for (std::size_t i = 0; i < file_overflow; ++i) {
    mru.recent_files.push_back(
        {std::filesystem::path("/home/u/proj/file") / std::to_string(i), "/home/u/proj"});
  }
  std::vector<std::byte> encoded;
  Expect(EncodeMruRecord(mru, &encoded), "over-cap mru record should encode (writer is uncapped)");
  PersistedMruState decoded;
  Expect(DecodeMruRecord(encoded, &decoded), "over-cap mru record should still decode");
  Expect(decoded.recent_project_roots.size() == RecentsService::MaxProjects(),
         "mru decode should cap project roots at MaxProjects()");
  Expect(decoded.recent_files.size() == RecentsService::MaxFiles(),
         "mru decode should cap recent files at MaxFiles()");
  Expect(decoded.recent_project_roots.front() == std::filesystem::path("/home/u/proj/0"),
         "mru decode should keep the newest project roots");
  Expect(decoded.recent_files.front().path == std::filesystem::path("/home/u/proj/file/0"),
         "mru decode should keep the newest recent files");
}

void TestPersistedStateMruRecordRequiresSchema() {
  PersistedMruState empty;
  std::vector<std::byte> encoded;
  Expect(EncodeMruRecord(empty, &encoded), "empty mru record encode should succeed");
  Expect(!encoded.empty(), "encoded mru record should at least carry the schema tag");
  PersistedMruState decoded;
  Expect(DecodeMruRecord(std::span<const std::byte>{}, &decoded) == false,
         "mru decode should fail when the schema record is missing");
}

void TestPersistedStateProjectConfigMigratesLegacyEditorPrefTags() {
  PersistedProjectConfigState base{
      .legacy_colorscheme_name = {},
      .settings = {},
      .commit_draft = std::nullopt,
      .branch_review = {},
  };
  std::vector<std::byte> encoded;
  Expect(EncodeProjectConfigRecord(base, &encoded),
         "legacy-tag base project config should encode");

  std::vector<std::byte> payload;
  microide::persistence::PrimitiveWriter writer(&payload);
  Expect(writer.WriteU32(8), "legacy tab-size payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(2, payload, &encoded),
         "legacy EditorTabSize tag should append");
  payload.clear();
  writer = microide::persistence::PrimitiveWriter(&payload);
  Expect(writer.WriteU32(3), "legacy indent-width payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(3, payload, &encoded),
         "legacy EditorIndentWidth tag should append");
  payload.clear();
  writer = microide::persistence::PrimitiveWriter(&payload);
  Expect(writer.WriteBool(true), "legacy soft-tabs payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(4, payload, &encoded),
         "legacy EditorSoftTabs tag should append");

  PersistedProjectConfigState decoded;
  Expect(DecodeProjectConfigRecord(encoded, &decoded),
         "project config with legacy editor-pref tags should decode");
  const auto find = [&](std::string_view id) -> const std::string* {
    for (const auto& [key, value] : decoded.settings) {
      if (key == id) {
        return &value;
      }
    }
    return nullptr;
  };
  const std::string* tab_size = find("editor.tab_size");
  const std::string* indent_width = find("editor.indent_width");
  const std::string* soft_tabs = find("editor.soft_tabs");
  Expect(tab_size != nullptr && *tab_size == "8",
         "legacy EditorTabSize should migrate into editor.tab_size");
  Expect(indent_width != nullptr && *indent_width == "3",
         "legacy EditorIndentWidth should migrate into editor.indent_width");
  Expect(soft_tabs != nullptr && *soft_tabs == "true",
         "legacy EditorSoftTabs should migrate into editor.soft_tabs");

  PersistedProjectConfigState with_setting{
      .legacy_colorscheme_name = {},
      .settings = {{"editor.tab_size", "2"}},
      .commit_draft = std::nullopt,
      .branch_review = {},
  };
  std::vector<std::byte> encoded_with_setting;
  Expect(EncodeProjectConfigRecord(with_setting, &encoded_with_setting),
         "project config with modern setting should encode");
  payload.clear();
  writer = microide::persistence::PrimitiveWriter(&payload);
  Expect(writer.WriteU32(8), "legacy tab-size payload should encode");
  Expect(microide::persistence::AppendTaggedRecord(2, payload, &encoded_with_setting),
         "legacy EditorTabSize tag should append after modern setting");
  PersistedProjectConfigState decoded_with_setting;
  Expect(DecodeProjectConfigRecord(encoded_with_setting, &decoded_with_setting),
         "project config with both should decode");
  int tab_size_entries = 0;
  const std::string* resolved_tab_size = nullptr;
  for (const auto& [key, value] : decoded_with_setting.settings) {
    if (key == "editor.tab_size") {
      ++tab_size_entries;
      resolved_tab_size = &value;
    }
  }
  Expect(tab_size_entries == 1 && resolved_tab_size != nullptr && *resolved_tab_size == "2",
         "a modern editor.tab_size setting should win over the legacy tag");
}

void TestPersistenceServiceGuardsCorruptPrimaryFromBackupOverwrite() {
  using microide::persistence::PersistedRecordReader;
  using microide::persistence::PersistedRecordWriter;
  using microide::workspace::PersistenceService;

  TemporaryDirectory temp_dir;
  const std::filesystem::path path = temp_dir.path() / "user.config";
  PersistenceService service;

  PersistedUserConfigState v1{.ui_scale = 1.0f, .settings = {{"theme", "backup-good"}}};
  Expect(service.SaveUserConfig(path, v1), "first save should succeed");
  service.FlushPendingWrites();
  PersistedUserConfigState v2{.ui_scale = 1.0f, .settings = {{"theme", "current"}}};
  Expect(service.SaveUserConfig(path, v2), "second save should rotate v1 into the backup");
  service.FlushPendingWrites();
  Expect(std::filesystem::exists(PersistedRecordWriter::BackupPathFor(path)),
         "a backup of the prior primary should exist");

  WriteFile(path, "corrupt-not-a-valid-record-header");

  PersistedUserConfigState loaded;
  Expect(service.LoadUserConfig(path, &loaded), "load should recover from the backup");
  Expect(loaded.settings.size() == 1 && loaded.settings[0].second == "backup-good",
         "the recovered state should be the backup contents (v1)");

  Expect(service.SaveUserConfig(path, loaded), "no-op save should report success");
  service.FlushPendingWrites();
  {
    const auto reread = PersistedRecordReader::ReadFile(path);
    Expect(reread.has_value() && reread->used_backup,
           "the primary must still be corrupt (the stale overwrite was suppressed)");
  }

  loaded.settings[0].second = "user-edited";
  Expect(service.SaveUserConfig(path, loaded), "a mutated save should write through");
  service.FlushPendingWrites();
  {
    const auto reread = PersistedRecordReader::ReadFile(path);
    Expect(reread.has_value() && !reread->used_backup,
           "the primary should be valid again after a mutated save");
    PersistedUserConfigState healed;
    Expect(DecodeUserConfigRecord(reread->body, &healed), "the healed primary should decode");
    Expect(healed.settings.size() == 1 && healed.settings[0].second == "user-edited",
           "the healed primary should hold the mutated state, not the stale backup");
  }
}

void TestPersistenceServiceSkipsRewritingIdenticalState() {
  using microide::persistence::PersistedRecordReader;
  using microide::persistence::PersistedRecordWriter;
  using microide::workspace::PersistenceService;

  TemporaryDirectory temp_dir;
  const std::filesystem::path path = temp_dir.path() / "user.config";
  PersistenceService service;

  PersistedUserConfigState state{.ui_scale = 1.0f, .settings = {{"theme", "dark"}}};
  Expect(service.SaveUserConfig(path, state), "first save should succeed");
  service.FlushPendingWrites();
  Expect(std::filesystem::exists(path), "the record should exist after the first save");
  Expect(!std::filesystem::exists(PersistedRecordWriter::BackupPathFor(path)),
         "a first save has no prior primary to rotate into a backup");

  Expect(service.SaveUserConfig(path, state), "an unchanged save should report success");
  service.FlushPendingWrites();
  Expect(!std::filesystem::exists(PersistedRecordWriter::BackupPathFor(path)),
         "an unchanged save must not rewrite the record (no backup rotation)");

  state.settings[0].second = "light";
  Expect(service.SaveUserConfig(path, state), "a changed save should write through");
  service.FlushPendingWrites();
  Expect(std::filesystem::exists(PersistedRecordWriter::BackupPathFor(path)),
         "a real write rotates the previous primary into the backup");
  {
    const auto reread = PersistedRecordReader::ReadFile(path);
    PersistedUserConfigState reloaded;
    Expect(reread.has_value() && DecodeUserConfigRecord(reread->body, &reloaded),
           "the rewritten primary should decode");
    Expect(reloaded.settings.size() == 1 && reloaded.settings[0].second == "light",
           "the rewritten primary should hold the changed state");
  }

  std::error_code error;
  std::filesystem::remove(path, error);
  Expect(!std::filesystem::exists(path), "the record should be gone before the recreate check");
  Expect(service.SaveUserConfig(path, state), "an identical save should recreate a missing record");
  service.FlushPendingWrites();
  Expect(std::filesystem::exists(path),
         "a save must not be skipped against a record that no longer exists");

  PersistenceService fresh_service;
  PersistedUserConfigState loaded;
  Expect(fresh_service.LoadUserConfig(path, &loaded), "load should succeed");
  std::filesystem::remove(PersistedRecordWriter::BackupPathFor(path), error);
  Expect(fresh_service.SaveUserConfig(path, loaded), "an unchanged post-load save should succeed");
  fresh_service.FlushPendingWrites();
  Expect(!std::filesystem::exists(PersistedRecordWriter::BackupPathFor(path)),
         "a save of exactly what was loaded must not rewrite the record");
}

void TestPersistedStateNoteRemindersRoundTrip() {
  using microide::project::notes::ReminderRepeat;
  const PersistedNoteRemindersState state{.reminders = {
                                              PersistedNoteReminder{.note = "general/plan.md", .due = 1'800'000'000},
                                              PersistedNoteReminder{.note = "projects/app-1a2b/todo.md",
                                                                    .due = 1'800'000'500,
                                                                    .repeat = ReminderRepeat{.weekdays = 0x3E,
                                                                                             .minute_of_day = 540},
                                                                    .unseen = true},
                                              PersistedNoteReminder{.note = "general/fired.md", .unseen = true},
                                          }};
  std::vector<std::byte> encoded;
  Expect(EncodeNoteRemindersRecord(state, &encoded), "note reminders encode");
  PersistedNoteRemindersState decoded;
  Expect(DecodeNoteRemindersRecord(encoded, &decoded), "note reminders decode");
  Expect(decoded.reminders == state.reminders, "every field of every reminder round-trips in order");

  PersistedNoteRemindersState no_schema;
  Expect(!DecodeNoteRemindersRecord(std::span<const std::byte>(encoded).subspan(encoded.size()), &no_schema),
         "a record without its schema does not decode");
}

void TestPersistedStateNoteRemindersDropsUnusableEntries() {
  using microide::project::notes::ReminderRepeat;
  PersistedNoteRemindersState state{.reminders = {
                                        PersistedNoteReminder{.note = "general/kept.md", .due = 100},
                                        PersistedNoteReminder{.note = "general/kept.md", .due = 200},
                                        PersistedNoteReminder{.note = "general/no-days.md",
                                                              .due = 100,
                                                              .repeat = ReminderRepeat{.weekdays = 0}},
                                        PersistedNoteReminder{.note = "general/late.md",
                                                              .due = 100,
                                                              .repeat = ReminderRepeat{.minute_of_day = 1440}},
                                        PersistedNoteReminder{.note = "/etc/passwd.md", .due = 100},
                                        PersistedNoteReminder{.note = "../outside.md", .due = 100},
                                        PersistedNoteReminder{.note = "general/../../outside.md", .due = 100},
                                        PersistedNoteReminder{.note = "", .due = 100},
                                        PersistedNoteReminder{.note = "general/nothing.md"},
                                        PersistedNoteReminder{.note = "general/negative.md", .due = -5},
                                    }};
  std::vector<std::byte> encoded;
  Expect(EncodeNoteRemindersRecord(state, &encoded), "encode");
  PersistedNoteRemindersState decoded;
  Expect(DecodeNoteRemindersRecord(encoded, &decoded), "unusable entries do not fail the file");
  Expect(decoded.reminders.size() == 1 && decoded.reminders[0].note == "general/kept.md" &&
             decoded.reminders[0].due == 100,
         [&] { return "only the first usable entry survives, got " + std::to_string(decoded.reminders.size()); });

  PersistedNoteRemindersState many;
  for (std::size_t i = 0; i < microide::workspace::kMaxPersistedNoteReminders + 10; ++i) {
    many.reminders.push_back(
        PersistedNoteReminder{.note = "general/n" + std::to_string(i) + ".md", .due = 1000 + static_cast<std::int64_t>(i)});
  }
  Expect(EncodeNoteRemindersRecord(many, &encoded), "encode many");
  Expect(DecodeNoteRemindersRecord(encoded, &decoded) &&
             decoded.reminders.size() == microide::workspace::kMaxPersistedNoteReminders,
         "the reminder count is capped on decode");
}

void TestPersistedStateNoteRemindersThroughThePersistenceService() {
  TemporaryDirectory temp;
  const std::filesystem::path path = temp.path() / "reminders";
  const PersistedNoteRemindersState state{
      .reminders = {PersistedNoteReminder{.note = "general/plan.md", .due = 1'800'000'000}}};
  {
    microide::workspace::PersistenceService persistence;
    Expect(persistence.SaveNoteReminders(path, state), "save queues the record");
    persistence.FlushPendingWrites();
  }
  microide::workspace::PersistenceService persistence;
  PersistedNoteRemindersState loaded;
  Expect(persistence.LoadNoteReminders(path, &loaded) && loaded.reminders == state.reminders,
         "the saved reminders load back");
  PersistedNoteRemindersState missing;
  Expect(!persistence.LoadNoteReminders(temp.path() / "absent", &missing) && missing.reminders.empty(),
         "no file loads nothing");
}

void TestPersistedStateNotesExpandedFoldersAreUntrusted() {
  PersistedProjectSessionState session;
  session.notes_expanded_folders = {"Work",     "../outside", "/etc",  ".sync",      "Work/.hidden", "a//b",
                                    "attachments", "Work/attachments", "",  "Work/Clients", "Work"};
  std::vector<std::byte> encoded;
  Expect(EncodeProjectSessionRecord(session, &encoded), "encode");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(encoded, &decoded), "an unusable folder does not fail the session");
  Expect(decoded.notes_expanded_folders == std::vector<std::string>{"Work", "Work/Clients"},
         [&] {
           std::string got;
           for (const std::string& folder : decoded.notes_expanded_folders) {
             got += "[" + folder + "]";
           }
           return "only notes folders survive, once each; got " + got;
         });

  PersistedProjectSessionState many;
  for (std::size_t i = 0; i < microide::workspace::kMaxPersistedNotesExpandedFolders + 10; ++i) {
    many.notes_expanded_folders.push_back("F" + std::to_string(i));
  }
  Expect(EncodeProjectSessionRecord(many, &encoded), "encode many");
  Expect(DecodeProjectSessionRecord(encoded, &decoded) &&
             decoded.notes_expanded_folders.size() == microide::workspace::kMaxPersistedNotesExpandedFolders,
         "the expanded folder count is capped on decode");
}

void TestPersistedStateRetiredNotesSectionsTagIsIgnored() {
  constexpr std::uint16_t kRetiredNotesCollapsedSectionsTag = 27;
  std::vector<std::byte> encoded;
  Expect(EncodeProjectSessionRecord(PersistedProjectSessionState{}, &encoded), "encode");
  const std::array<std::byte, 1> bits{std::byte{0b10}};
  Expect(microide::persistence::AppendTaggedRecord(kRetiredNotesCollapsedSectionsTag, bits, &encoded),
         "append the retired tag");
  PersistedProjectSessionState decoded;
  Expect(DecodeProjectSessionRecord(encoded, &decoded) && decoded.notes_expanded_folders.empty(),
         "a session holding the old collapsed-section bits decodes and expands nothing");
}

void TestPersistedStateNotesLayoutRoundTrip() {
  using microide::project::notes::LegacyFolderMove;
  const PersistedNotesLayoutState state{
      .moves = {LegacyFolderMove{.from = "general", .to = "General"},
                LegacyFolderMove{.from = "projects/taskflow-16cda35a3934521a", .to = "taskflow"},
                LegacyFolderMove{.from = "projects/server-0f3a5b7c9d1e2f40", .to = "server 2"}},
      .complete = true};
  std::vector<std::byte> encoded;
  Expect(EncodeNotesLayoutRecord(state, &encoded), "notes layout encodes");
  PersistedNotesLayoutState decoded;
  Expect(DecodeNotesLayoutRecord(encoded, &decoded), "notes layout decodes");
  Expect(decoded.moves == state.moves && decoded.complete, "every move round-trips in order, and complete");

  const PersistedNotesLayoutState planned{.moves = state.moves, .complete = false};
  Expect(EncodeNotesLayoutRecord(planned, &encoded) && DecodeNotesLayoutRecord(encoded, &decoded) &&
             decoded.moves == state.moves && !decoded.complete,
         "a planned, unfinished migration round-trips as unfinished");

  PersistedNotesLayoutState no_schema;
  Expect(!DecodeNotesLayoutRecord(std::span<const std::byte>(encoded).subspan(encoded.size()), &no_schema),
         "a record without its schema does not decode");
}

void TestPersistedStateNotesLayoutDropsUnsafeMoves() {
  using microide::project::notes::LegacyFolderMove;
  const PersistedNotesLayoutState state{
      .moves = {LegacyFolderMove{.from = "projects/app-1a2b3c4d5e6f7a8b", .to = "app"},
                LegacyFolderMove{.from = "projects/../../etc", .to = "etc"},
                LegacyFolderMove{.from = "general", .to = "../outside"},
                LegacyFolderMove{.from = "general", .to = ".sync"},
                LegacyFolderMove{.from = "projects/x-1a2b3c4d5e6f7a8b", .to = "a/b"},
                LegacyFolderMove{.from = "/home", .to = "home"}},
      .complete = true};
  std::vector<std::byte> encoded;
  Expect(EncodeNotesLayoutRecord(state, &encoded), "encode");
  PersistedNotesLayoutState decoded;
  Expect(DecodeNotesLayoutRecord(encoded, &decoded), "an unsafe move does not fail the record");
  Expect(decoded.moves.size() == 1 && decoded.moves[0].to == "app",
         [&] { return "only the safe move survives, got " + std::to_string(decoded.moves.size()); });

  PersistedNotesLayoutState many;
  for (std::size_t i = 0; i < microide::workspace::kMaxPersistedNotesLayoutMoves + 10; ++i) {
    many.moves.push_back(LegacyFolderMove{.from = "projects/p" + std::to_string(i) + "-1a2b3c4d5e6f7a8b",
                                          .to = "p" + std::to_string(i)});
  }
  Expect(EncodeNotesLayoutRecord(many, &encoded) && DecodeNotesLayoutRecord(encoded, &decoded) &&
             decoded.moves.size() == microide::workspace::kMaxPersistedNotesLayoutMoves,
         "the move count is capped on decode");
}

void TestPersistedStateNotesLayoutThroughThePersistenceService() {
  using microide::project::notes::LegacyFolderMove;
  TemporaryDirectory temp;
  const std::filesystem::path path = temp.path() / "notes-layout";
  const PersistedNotesLayoutState state{.moves = {LegacyFolderMove{.from = "general", .to = "General"}},
                                        .complete = true};
  {
    microide::workspace::PersistenceService persistence;
    Expect(persistence.SaveNotesLayout(path, state), "save queues the record");
    persistence.FlushPendingWrites();
  }
  microide::workspace::PersistenceService persistence;
  PersistedNotesLayoutState loaded;
  Expect(persistence.LoadNotesLayout(path, &loaded) && loaded.moves == state.moves && loaded.complete,
         "the saved layout loads back");
  PersistedNotesLayoutState missing;
  Expect(!persistence.LoadNotesLayout(temp.path() / "absent", &missing) && missing.moves.empty() &&
             !missing.complete,
         "no file loads nothing");
}

void RegisterPersistedStateRecordTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PersistedStateRecord/NotesExpandedFoldersAreUntrusted",
          TestPersistedStateNotesExpandedFoldersAreUntrusted);
  AddTest(tests, "PersistedStateRecord/RetiredNotesSectionsTagIsIgnored",
          TestPersistedStateRetiredNotesSectionsTagIsIgnored);
  AddTest(tests, "PersistedStateRecord/NotesLayoutRoundTrip", TestPersistedStateNotesLayoutRoundTrip);
  AddTest(tests, "PersistedStateRecord/NotesLayoutDropsUnsafeMoves", TestPersistedStateNotesLayoutDropsUnsafeMoves);
  AddTest(tests, "PersistedStateRecord/NotesLayoutThroughThePersistenceService",
          TestPersistedStateNotesLayoutThroughThePersistenceService);
  AddTest(tests, "PersistedStateRecord/PersistenceServiceSkipsRewritingIdenticalState",
          TestPersistenceServiceSkipsRewritingIdenticalState);
  AddTest(tests, "PersistedStateRecord/PersistenceServiceGuardsCorruptPrimaryFromBackupOverwrite",
          TestPersistenceServiceGuardsCorruptPrimaryFromBackupOverwrite);
  AddTest(tests, "PersistedStateRecord/ProjectConfigMigratesLegacyEditorPrefTags",
          TestPersistedStateProjectConfigMigratesLegacyEditorPrefTags);
  AddTest(tests, "PersistedStateRecord/MruRoundTrip", TestPersistedStateMruRecordRoundTrip);
  AddTest(tests, "PersistedStateRecord/MruProjectIds", TestPersistedStateMruProjectIds);
  AddTest(tests, "PersistedStateRecord/NoteRemindersRoundTrip", TestPersistedStateNoteRemindersRoundTrip);
  AddTest(tests, "PersistedStateRecord/NoteRemindersDropsUnusableEntries",
          TestPersistedStateNoteRemindersDropsUnusableEntries);
  AddTest(tests, "PersistedStateRecord/NoteRemindersThroughThePersistenceService",
          TestPersistedStateNoteRemindersThroughThePersistenceService);
  AddTest(tests, "PersistedStateRecord/WorkspaceSessionProjectIds", TestPersistedStateWorkspaceSessionProjectIds);
  AddTest(tests, "PersistedStateRecord/MruEnforcesCaps",
          TestPersistedStateMruRecordEnforcesCaps);
  AddTest(tests, "PersistedStateRecord/MruRequiresSchema",
          TestPersistedStateMruRecordRequiresSchema);
  AddTest(tests, "PersistedStateRecord/RejectsAdversarialLengthWithoutOom",
          TestPersistedStateRejectsAdversarialLengthWithoutOom);
  AddTest(tests, "PersistedStateRecord/UserAndProjectConfigRoundTrip",
          TestPersistedStateUserAndProjectConfigRecordRoundTrip);
  AddTest(tests, "PersistedStateRecord/ConfigRecordDropsOnlyTheInvalidSettingId",
          TestPersistedStateConfigRecordDropsOnlyTheInvalidSettingId);
  AddTest(tests, "PersistedStateRecord/ConfigRecordsRoundTripRandomContent",
          TestPersistedStateConfigRecordsRoundTripRandomContent);
  AddTest(tests, "PersistedState/ConfigDedupesDuplicateSettingIds",
          TestPersistedStateConfigDedupesDuplicateSettingIds);
  AddTest(tests, "PersistedState/ConfigDedupesDisabledIds",
          TestPersistedStateConfigDedupesDisabledIds);
  AddTest(tests, "PersistedState/CommitDraftBodyBudget",
          TestPersistedStateCommitDraftBodyBudget);
  AddTest(tests, "PersistedStateRecord/ProjectSessionTerminalLayoutRoundTrips",
          TestPersistedStateProjectSessionTerminalLayoutRoundTrips);
  AddTest(tests, "PersistedStateRecord/ProjectSessionRoundTripsFoldsAndClosedEditors",
          TestPersistedStateProjectSessionRoundTripsFoldsAndClosedEditors);
  AddTest(tests, "PersistedStateRecord/ProjectSessionDecodeHonorsTabCap",
          TestPersistedStateProjectSessionDecodeHonorsTabCap);
  AddTest(tests, "PersistedStateRecord/ProjectSessionSkipsOverCapGroupsBeforeDecoding",
          TestPersistedStateProjectSessionSkipsOverCapGroupsBeforeDecoding);
  AddTest(tests, "PersistedStateRecord/ProjectSessionRepeatedSplitTreeReplaces",
          TestPersistedStateProjectSessionRepeatedSplitTreeReplaces);
  AddTest(tests, "PersistedStateRecord/ProjectSessionRoundTripOmitsChatRegistry",
          TestPersistedStateProjectSessionRoundTripOmitsChatRegistry);
  AddTest(tests, "PersistedStateRecord/ProjectSessionAcceptsLegacyChatRegistryTag",
          TestPersistedStateProjectSessionAcceptsLegacyChatRegistryTag);
  AddTest(tests, "PersistedStateRecord/ProjectSessionRoundTripsRandomContent",
          TestPersistedStateProjectSessionRoundTripsRandomContent);
  AddTest(tests, "PersistedStateRecord/ProjectSessionRoundTripsTreeState",
          TestPersistedStateProjectSessionRoundTripsTreeState);
  AddTest(tests, "PersistedStateRecord/AReadingViewIsARecordOfItsOwn", TestAReadingViewIsARecordOfItsOwn);
  AddTest(tests, "PersistedStateRecord/TheReadingViewSeedDecodes", TestTheReadingViewSeedDecodes);
  AddTest(tests, "PersistedStateRecord/AReviewCommentKeepsItsSentStamp",
          TestPersistedStateRecordAReviewCommentKeepsItsSentStamp);
  AddTest(tests, "PersistedStateRecord/AReviewTargetSavedWithAMergeBaseStillLoads",
          TestPersistedStateRecordAReviewTargetSavedWithAMergeBaseStillLoads);
  AddTest(tests, "PersistedStateRecord/DecodersSkipUnknownTags",
          TestPersistedStateRecordDecodersSkipUnknownTags);
  AddTest(tests, "PersistedStateRecord/ProjectSessionDefaultsMissingOutgoingBaseChoiceToAuto",
          TestPersistedStateProjectSessionDefaultsMissingOutgoingBaseChoiceToAuto);
  AddTest(tests, "PersistedStateRecord/DebugStateRoundTrip", TestPersistedStateDebugStateRoundTrip);
  AddTest(tests, "PersistedStateRecord/DebugStateBackwardCompatNoWatch",
          TestPersistedStateDebugStateBackwardCompatNoWatch);
  AddTest(tests, "PersistedStateRecord/DebugStateSpecialCharacters",
          TestPersistedStateDebugStateSpecialCharacters);
  AddTest(tests, "PersistedStateRecord/DebugStateRequiresSchema",
          TestPersistedStateDebugStateRequiresSchema);
  AddTest(tests, "PersistedStateRecord/DebugStateEnforcesDecodeCaps",
          TestPersistedStateDebugStateEnforcesDecodeCaps);
  AddTest(tests, "PersistedStateRecord/CompareTabReviewFieldsRoundTrip",
          TestPersistedStateCompareTabReviewFieldsRoundTrip);
  AddTest(tests, "PersistedStateRecord/ARecordWrittenInPlaceIsTheRecordAppended",
          TestARecordWrittenInPlaceIsTheRecordAppended);
  AddTest(tests, "PersistedStateRecord/ASessionWithABigBufferIsEncodedIntoOneAllocation",
          TestASessionWithABigBufferIsEncodedIntoOneAllocation);
}

}
