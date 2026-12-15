#include "TestSupport.h"
#include "support/SoftwareCanvas.h"

#include "editor/EditorRowRecord.h"
#include "render/DrawRecorder.h"
#include "render/ScopedRenderClip.h"
#include "render/SurfacePrimitives.h"
#include "workspace/render/DerivedDamage.h"
#include "workspace/render/PreparedFrameState.h"
#include "workspace/render/RowKeyVerification.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <string>
#include <unordered_set>
#include <vector>

namespace microide::tests {
namespace {

using workspace::DerivedDamage;
using workspace::DerivedSurface;
using workspace::PaintFingerprint;

std::vector<SDL_FRect> Commit(DerivedDamage& damage, const std::vector<DerivedDamage::Unit>& units) {
  std::vector<DerivedDamage::Unit>& frame = damage.Begin(DerivedSurface::StatusBar);
  frame = units;
  std::vector<SDL_FRect> damaged;
  damage.Commit(DerivedSurface::StatusBar, [&](const SDL_FRect& rect) { damaged.push_back(rect); });
  return damaged;
}

bool Same(const SDL_FRect& a, const SDL_FRect& b) {
  return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

void TestDerivedDamageRepaintsWhatChanged() {
  DerivedDamage damage;
  const SDL_FRect a{0, 0, 10, 10};
  const SDL_FRect b{10, 0, 10, 10};
  Expect(Commit(damage, {{a, 1}, {b, 2}}).empty(), "the first frame paints whole: no derived damage");
  Expect(Commit(damage, {{a, 1}, {b, 2}}).empty(), "nothing changed, nothing damaged");

  auto changed = Commit(damage, {{a, 1}, {b, 3}});
  Expect(changed.size() == 1 && Same(changed[0], b), "a changed unit damages its rect, and only it");

  const SDL_FRect b_moved{12, 0, 10, 10};
  auto moved = Commit(damage, {{a, 1}, {b_moved, 3}});
  Expect(moved.size() == 1 && Same(moved[0], SDL_FRect{10, 0, 12, 10}),
         "a unit that slid damages where it was and where it is, as one rect");
  const SDL_FRect b_far{60, 0, 10, 10};
  auto far = Commit(damage, {{a, 1}, {b_far, 3}});
  Expect(far.size() == 2 && Same(far[0], b_moved) && Same(far[1], b_far),
         "a unit that moved away damages where it was and where it is");
  const SDL_FRect b_diagonal{62, 2, 10, 10};
  auto diagonal = Commit(damage, {{a, 1}, {b_diagonal, 3}});
  Expect(diagonal.size() == 2 && Same(diagonal[0], b_far) && Same(diagonal[1], b_diagonal),
         "a unit that moved on both axes damages its two rects, not their box");
  (void)Commit(damage, {{a, 1}, {b_moved, 3}});

  const SDL_FRect c{30, 0, 10, 10};
  auto appeared = Commit(damage, {{a, 1}, {b_moved, 3}, {c, 4}});
  Expect(appeared.size() == 1 && Same(appeared[0], c), "a unit that appeared damages its rect");
  auto gone = Commit(damage, {{a, 1}, {b_moved, 3}});
  Expect(gone.size() == 1 && Same(gone[0], c), "a unit that went away damages where it was");

  Expect(Commit(damage, {}).size() == 2, "a surface that stops showing damages where its units were");
  auto again = Commit(damage, {{a, 1}});
  Expect(again.size() == 1 && Same(again[0], a), "and where they appear when it shows again");
}

void TestDerivedDamageCoalescesScatteredChangesInASurface() {
  DerivedDamage damage;
  std::vector<DerivedDamage::Unit> rows;
  for (int i = 0; i < 10; ++i) {
    rows.push_back({SDL_FRect{0, static_cast<float>(i * 20), 100, 20}, 1});
  }
  Expect(Commit(damage, rows).empty(), "the first frame paints whole");

  auto two = rows;
  two[1].fingerprint = 2;
  two[8].fingerprint = 2;
  auto apart = Commit(damage, two);
  Expect(apart.size() == 2 && Same(apart[0], two[1].rect) &&
             Same(apart[1], two[8].rect),
         "two changed rows damage their own rects: " + std::to_string(apart.size()));

  auto five = two;
  for (const int i : {0, 2, 4, 6, 9}) {
    five[i].fingerprint = 3;
  }
  auto merged = Commit(damage, five);
  Expect(merged.size() == 2, "five scattered rows damage two rects: " + std::to_string(merged.size()));
  for (const int i : {0, 2, 4, 6, 9}) {
    const SDL_FRect& row = five[i].rect;
    bool covered = false;
    for (const SDL_FRect& rect : merged) {
      covered = covered || (rect.y <= row.y && rect.y + rect.h >= row.y + row.h);
    }
    Expect(covered, "changed row " + std::to_string(i) + " is covered");
  }
}

void TestPaintFingerprintFoldsEveryValue() {
  const auto base = [] {
    return PaintFingerprint().Add(std::string_view("Ln 1, Col 1")).Add(SDL_FRect{1, 2, 3, 4})
        .Add(SDL_Color{1, 2, 3, 4}).Add(true).Add(7);
  };
  const std::uint64_t reference = base().value();
  Expect(PaintFingerprint().Add(std::string_view("Ln 1, Col 2")).Add(SDL_FRect{1, 2, 3, 4})
                 .Add(SDL_Color{1, 2, 3, 4}).Add(true).Add(7).value() != reference, "text");
  Expect(PaintFingerprint().Add(std::string_view("Ln 1, Col 1")).Add(SDL_FRect{1, 2, 3, 5})
                 .Add(SDL_Color{1, 2, 3, 4}).Add(true).Add(7).value() != reference, "rect");
  Expect(PaintFingerprint().Add(std::string_view("Ln 1, Col 1")).Add(SDL_FRect{1, 2, 3, 4})
                 .Add(SDL_Color{1, 2, 3, 5}).Add(true).Add(7).value() != reference, "color");
  Expect(PaintFingerprint().Add(std::string_view("Ln 1, Col 1")).Add(SDL_FRect{1, 2, 3, 4})
                 .Add(SDL_Color{1, 2, 3, 4}).Add(false).Add(7).value() != reference, "flag");
  Expect(PaintFingerprint().Add(std::string_view("Ln 1, Col 1")).Add(SDL_FRect{1, 2, 3, 4})
                 .Add(SDL_Color{1, 2, 3, 4}).Add(true).Add(8).value() != reference, "integer");
  Expect(PaintFingerprint().Add(std::string_view("ab")).Add(std::string_view("c")).value() !=
             PaintFingerprint().Add(std::string_view("a")).Add(std::string_view("bc")).value(),
         "string boundaries are part of the fingerprint");
}

void TestPaintFingerprintKeepsNearbyInputsApart() {
  std::unordered_set<std::uint64_t> seen;
  for (int a = 0; a < 256; ++a) {
    for (int b = 0; b < 256; ++b) {
      seen.insert(PaintFingerprint().Add(a).Add(b).value());
    }
  }
  Expect(seen.size() == 256u * 256u, "every pair of small integers has its own fingerprint: " +
                                         std::to_string(seen.size()));

  seen.clear();
  std::size_t texts = 0;
  for (std::size_t length = 0; length <= 40; ++length) {
    const std::string base(length, 'a');
    seen.insert(PaintFingerprint().Add(std::string_view(base)).value());
    ++texts;
    for (std::size_t at = 0; at < length; ++at) {
      for (const char changed : {'b', 'A', '\0', '\x80'}) {
        std::string text = base;
        text[at] = changed;
        seen.insert(PaintFingerprint().Add(std::string_view(text)).value());
        ++texts;
      }
    }
  }
  Expect(seen.size() == texts, "a text that differs in one byte, or in length, has its own fingerprint: " +
                                   std::to_string(seen.size()) + " of " + std::to_string(texts));

  seen.clear();
  std::size_t rects = 0;
  for (int field = 0; field < 4; ++field) {
    for (int step = 1; step <= 64; ++step) {
      SDL_FRect rect{10.0f, 20.0f, 30.0f, 40.0f};
      (field == 0 ? rect.x : field == 1 ? rect.y : field == 2 ? rect.w : rect.h) += 0.25f * static_cast<float>(step);
      seen.insert(PaintFingerprint().Add(rect).value());
      ++rects;
    }
  }
  Expect(seen.size() == rects, "a rect that moved or resized by a quarter pixel has its own fingerprint");
  Expect(PaintFingerprint().Add(SDL_FRect{1, 2, 3, 4}).value() != PaintFingerprint().Add(SDL_FRect{2, 1, 3, 4}).value() &&
             PaintFingerprint().Add(SDL_FRect{1, 2, 3, 4}).value() != PaintFingerprint().Add(SDL_FRect{1, 2, 4, 3}).value(),
         "a rect's fields are not interchangeable");
}

void TestAStatusBarSegmentsFingerprintCoversWhatItPaints() {
  using Segment = workspace::PreparedFrameState::StatusBarSegmentPaint;
  const SDL_Color background{10, 10, 10, 255};
  Segment base{.row = SDL_FRect{1, 2, 60, 18}, .color = SDL_Color{200, 200, 200, 255}, .hovered = false,
               .dirty_dot = SDL_FRect{50, 2, 6, 18}, .dirty_dot_color = SDL_Color{150, 150, 150, 255}};
  base.runs.push_back(workspace::StatusRunPaint{.glyph_rect = SDL_FRect{1, 2, 12, 18},
                                                .glyph = workspace::StatusGlyph::Branch,
                                                .glyph_color = SDL_Color{200, 200, 200, 255},
                                                .text_x = 17,
                                                .text = "main"});
  const std::uint64_t reference = workspace::FingerprintOf(base, background);
  const auto differs = [&](const char* what, const auto& change) {
    Segment changed = base;
    change(changed);
    Expect(workspace::FingerprintOf(changed, background) != reference, what);
  };
  differs("the row", [](Segment& s) { s.row.x = 2; });
  differs("the color", [](Segment& s) { s.color.r = 201; });
  differs("the hover", [](Segment& s) { s.hovered = true; });
  differs("the dirty dot", [](Segment& s) { s.dirty_dot = {}; });
  differs("the dirty dot's colour", [](Segment& s) { s.dirty_dot_color.g = 151; });
  differs("a run's glyph rect", [](Segment& s) { s.runs[0].glyph_rect.x = 2; });
  differs("a run's glyph", [](Segment& s) { s.runs[0].glyph = workspace::StatusGlyph::Host; });
  differs("a run's glyph colour", [](Segment& s) { s.runs[0].glyph_color.b = 201; });
  differs("a run's text position", [](Segment& s) { s.runs[0].text_x = 18; });
  differs("a run's text", [](Segment& s) { s.runs[0].text = "mainline"; });
  differs("a second run", [](Segment& s) { s.runs.push_back(workspace::StatusRunPaint{}); });
  Expect(workspace::FingerprintOf(base, SDL_Color{11, 10, 10, 255}) != reference, "the background");
}

void TestARowRecordsFingerprintCoversEveryFieldItDraws() {
  using Record = editor::EditorRowRecord;
  using Fingerprint = editor::EditorRowRecordFingerprint;
  const auto base = []() {
    Record record;
    record.y = 40.0f;
    record.line_height = 18.0f;
    record.gutter_x = 4.0f;
    record.gutter_width = 48.0f;
    record.text.fills.push_back({SDL_FRect{60, 40, 30, 18}, SDL_Color{1, 2, 3, 255}});
    record.text.runs.push_back({.x = 60.0f, .y = 41.0f, .color = SDL_Color{200, 200, 200, 255}, .text = "int x;"});
    record.text.underlines.push_back({SDL_FRect{60, 56, 30, 2}, SDL_Color{255, 0, 0, 255}});
    record.diagnostic_marker = editor::DiagnosticSeverity::Warning;
    record.plugin_mark = Record::PluginMark{editor::GutterIconShape::Dot, SDL_Color{9, 9, 9, 255}};
    record.breakpoint = Record::Breakpoint{};
    record.fold = Record::Fold{SDL_FRect{40, 44, 10, 10}, false};
    record.number = Record::Number{.x = 20.0f, .digits = {'1', '2'}, .length = 2};
    record.caret_x = 72.0f;
    record.ghost_text = std::string_view("ghost");
    record.secondary_caret_xs = {80.0f};
    record.trailing_texts.push_back({.x = 300.0f,
                                     .y = 41.0f,
                                     .foreground = SDL_Color{5, 5, 5, 255},
                                     .background = SDL_Color{6, 6, 6, 255},
                                     .on_background = true,
                                     .text = "hint"});
    record.blame = Record::Blame{.x = 400.0f, .y = 41.0f, .background = SDL_Color{7, 7, 7, 255}, .text = "me, now"};
    return record;
  };
  const Fingerprint reference = editor::FingerprintOf(base());
  Expect(editor::FingerprintOf(base()) == reference, "a record's fingerprint is a function of the record");
  struct Change {
    const char* what;
    Fingerprint::Part part;
    std::function<void(Record&)> apply;
  };
  const std::vector<Change> changes = {
      {"the row's y", Fingerprint::kTextPlace, [](Record& r) { r.y += 1.0f; }},
      {"the row's y, for the gutter", Fingerprint::kGutter, [](Record& r) { r.y += 1.0f; }},
      {"the line height", Fingerprint::kTextPlace, [](Record& r) { r.line_height += 1.0f; }},
      {"the line height, for the gutter", Fingerprint::kGutter, [](Record& r) { r.line_height += 1.0f; }},
      {"a fill's rect", Fingerprint::kTextFills, [](Record& r) { r.text.fills[0].rect.w += 1.0f; }},
      {"a fill's color", Fingerprint::kTextFills, [](Record& r) { r.text.fills[0].color.g = 9; }},
      {"a fill removed", Fingerprint::kTextFills, [](Record& r) { r.text.fills.clear(); }},
      {"a run's x", Fingerprint::kTextRunPositions, [](Record& r) { r.text.runs[0].x += 1.0f; }},
      {"a run's y", Fingerprint::kTextRunPositions, [](Record& r) { r.text.runs[0].y += 1.0f; }},
      {"a run's color", Fingerprint::kTextRunColors, [](Record& r) { r.text.runs[0].color.b = 1; }},
      {"a run's text", Fingerprint::kTextRunCharacters, [](Record& r) { r.text.runs[0].text = "int y;"; }},
      {"an underline's rect", Fingerprint::kTextUnderlines, [](Record& r) { r.text.underlines[0].rect.x += 1.0f; }},
      {"an underline's color", Fingerprint::kTextUnderlines, [](Record& r) { r.text.underlines[0].color.r = 1; }},
      {"the gutter's x", Fingerprint::kGutter, [](Record& r) { r.gutter_x += 1.0f; }},
      {"the gutter's width", Fingerprint::kGutter, [](Record& r) { r.gutter_width += 1.0f; }},
      {"the current line", Fingerprint::kGutter, [](Record& r) { r.on_current_line = true; }},
      {"the diagnostic marker", Fingerprint::kGutter, [](Record& r) { r.diagnostic_marker = editor::DiagnosticSeverity::Error; }},
      {"the diagnostic marker going", Fingerprint::kGutter, [](Record& r) { r.diagnostic_marker.reset(); }},
      {"the fix marker", Fingerprint::kGutter, [](Record& r) { r.fix_marker = true; }},
      {"the plugin mark's shape", Fingerprint::kGutter, [](Record& r) { r.plugin_mark->shape = editor::GutterIconShape::Diamond; }},
      {"the plugin mark's color", Fingerprint::kGutter, [](Record& r) { r.plugin_mark->color.r = 1; }},
      {"the plugin mark going", Fingerprint::kGutter, [](Record& r) { r.plugin_mark.reset(); }},
      {"the breakpoint verified", Fingerprint::kGutter, [](Record& r) { r.breakpoint->verified = true; }},
      {"the breakpoint's kind", Fingerprint::kGutter, [](Record& r) { r.breakpoint->kind = editor::BreakpointGutterKind::Logpoint; }},
      {"the breakpoint disabled", Fingerprint::kGutter, [](Record& r) { r.breakpoint->enabled = false; }},
      {"the breakpoint going", Fingerprint::kGutter, [](Record& r) { r.breakpoint.reset(); }},
      {"the execution marker", Fingerprint::kGutter, [](Record& r) { r.execution_marker = true; }},
      {"the fold's rect", Fingerprint::kGutter, [](Record& r) { r.fold->rect.y += 1.0f; }},
      {"the fold collapsed", Fingerprint::kGutter, [](Record& r) { r.fold->collapsed = true; }},
      {"the fold going", Fingerprint::kGutter, [](Record& r) { r.fold.reset(); }},
      {"the number's x", Fingerprint::kGutter, [](Record& r) { r.number->x += 1.0f; }},
      {"the number's digits", Fingerprint::kGutter, [](Record& r) { r.number->digits[1] = '3'; }},
      {"the number's length", Fingerprint::kGutter, [](Record& r) { r.number->length = 1; }},
      {"the number going", Fingerprint::kGutter, [](Record& r) { r.number.reset(); }},
      {"the caret's x", Fingerprint::kCarets, [](Record& r) { *r.caret_x += 1.0f; }},
      {"the caret going", Fingerprint::kCarets, [](Record& r) { r.caret_x.reset(); }},
      {"the ghost text", Fingerprint::kCarets, [](Record& r) { r.ghost_text = std::string_view("guess"); }},
      {"the ghost text going", Fingerprint::kCarets, [](Record& r) { r.ghost_text.reset(); }},
      {"a secondary caret's x", Fingerprint::kCarets, [](Record& r) { r.secondary_caret_xs[0] += 1.0f; }},
      {"a secondary caret added", Fingerprint::kCarets, [](Record& r) { r.secondary_caret_xs.push_back(90.0f); }},
      {"a trailing text's x", Fingerprint::kTrailing, [](Record& r) { r.trailing_texts[0].x += 1.0f; }},
      {"a trailing text's y", Fingerprint::kTrailing, [](Record& r) { r.trailing_texts[0].y += 1.0f; }},
      {"a trailing text's foreground", Fingerprint::kTrailing, [](Record& r) { r.trailing_texts[0].foreground.r = 1; }},
      {"a trailing text's background", Fingerprint::kTrailing, [](Record& r) { r.trailing_texts[0].background.r = 1; }},
      {"a trailing text losing its background", Fingerprint::kTrailing, [](Record& r) { r.trailing_texts[0].on_background = false; }},
      {"a trailing text's text", Fingerprint::kTrailing, [](Record& r) { r.trailing_texts[0].text = "hunt"; }},
      {"a trailing text removed", Fingerprint::kTrailing, [](Record& r) { r.trailing_texts.clear(); }},
      {"the blame's x", Fingerprint::kBlame, [](Record& r) { r.blame->x += 1.0f; }},
      {"the blame's y", Fingerprint::kBlame, [](Record& r) { r.blame->y += 1.0f; }},
      {"the blame's background", Fingerprint::kBlame, [](Record& r) { r.blame->background.r = 1; }},
      {"the blame's text", Fingerprint::kBlame, [](Record& r) { r.blame->text = "you, then"; }},
      {"the blame going", Fingerprint::kBlame, [](Record& r) { r.blame.reset(); }},
  };
  for (const Change& change : changes) {
    Record record = base();
    change.apply(record);
    const Fingerprint changed = editor::FingerprintOf(record);
    Expect(changed.parts[change.part] != reference.parts[change.part],
           std::string("a row record's fingerprint follows ") + change.what + " in its " +
               std::string(editor::EditorRowRecordPartName(change.part)) + " part");
  }
  Record cleared = base();
  cleared.Clear();
  Record empty;
  empty.y = cleared.y;
  empty.line_height = cleared.line_height;
  empty.gutter_x = cleared.gutter_x;
  empty.gutter_width = cleared.gutter_width;
  empty.on_current_line = cleared.on_current_line;
  Expect(editor::FingerprintOf(cleared) == editor::FingerprintOf(empty),
         "a cleared record carries nothing over from the row before it");
}

void TestADrawRecorderKeepsWhatWouldBeDrawnAndDrawsNothing() {
  SoftwareCanvas canvas{64, 32};
  render::FillRect(canvas.renderer(), SDL_FRect{0, 0, 64, 32}, SDL_Color{0, 0, 0, 255});
  std::vector<render::RecordedDraw> draws;
  {
    const render::DrawRecorder recorder(draws, true);
    Expect(render::ActiveDrawRecorder() == &recorder, "a recorder is active for its scope");
    render::FillRect(canvas.renderer(), SDL_FRect{2, 3, 10, 5}, SDL_Color{255, 0, 0, 255});
    render::SetDrawColor(canvas.renderer(), SDL_Color{0, 255, 0, 255});
    render::FillRectInDrawColor(canvas.renderer(), SDL_FRect{20, 3, 10, 5});
    {
      const render::ScopedRenderClip clip(canvas.renderer(), SDL_FRect{0, 0, 8, 32});
      render::FillRect(canvas.renderer(), SDL_FRect{4, 10, 20, 4}, SDL_Color{0, 0, 255, 255});
      render::FillRect(canvas.renderer(), SDL_FRect{40, 10, 20, 4}, SDL_Color{0, 0, 255, 255});
    }
  }
  Expect(render::ActiveDrawRecorder() == nullptr, "and gone after it");
  Expect(draws.size() == 3, "a draw wholly outside the clip is not kept; the others are");
  if (draws.size() == 3) {
    Expect(draws[0].extent.x == 2 && draws[0].extent.w == 10, "a fill keeps its rect");
    Expect(draws[0].hash != draws[1].hash, "two fills that differ have different hashes");
    Expect(draws[2].extent.x == 4 && draws[2].extent.w == 4, "a draw's extent is what its clip leaves of it");
    Expect(draws[0].what.find("fill") != std::string::npos, "a described draw says what it is");
  }
  std::vector<render::RecordedDraw> again;
  {
    const render::DrawRecorder recorder(again);
    render::FillRect(canvas.renderer(), SDL_FRect{2, 3, 10, 5}, SDL_Color{255, 0, 0, 255});
    render::FillRect(canvas.renderer(), SDL_FRect{2, 3, 10, 5}, SDL_Color{255, 0, 1, 255});
    render::FillRect(canvas.renderer(), SDL_FRect{2, 3, 11, 5}, SDL_Color{255, 0, 0, 255});
  }
  Expect(again.size() == 3 && !draws.empty() && again[0].hash == draws[0].hash, "the same draw hashes the same");
  Expect(again.size() == 3 && again[1].hash != again[0].hash && again[2].hash != again[0].hash,
         "a draw's hash follows its color and its rect");
  SDL_Surface* pixels = SDL_RenderReadPixels(canvas.renderer(), nullptr);
  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;
  Expect(pixels != nullptr && SDL_ReadSurfacePixel(pixels, 5, 5, &r, &g, &b, &a) && r == 0 && g == 0 && b == 0,
         "a recorded draw reaches no pixel");
  SDL_DestroySurface(pixels);
}

void TestAChangedDrawOutsideTheFramesDamageIsReported() {
  (void)workspace::TakeStaleRowKeys();
  const auto draw = [](std::uint64_t hash, SDL_FRect extent) {
    return render::RecordedDraw{.hash = hash, .extent = extent, .what = "probe"};
  };
  const SDL_FRect row_one{10, 20, 100, 18};
  const SDL_FRect row_two{10, 38, 100, 18};
  workspace::RecordedPaneDraws pane;
  const auto frame = [&](std::uint64_t id, std::vector<render::RecordedDraw> draws, bool full,
                         std::vector<SDL_FRect> damage) {
    pane.frame = id;
    pane.draws = std::move(draws);
    workspace::CheckChangedDrawsAreDamaged("pane", full, damage, pane);
    return workspace::TakeStaleRowKeys();
  };
  Expect(frame(1, {draw(1, row_one), draw(2, row_two)}, false, {}).empty(), "a first frame has nothing to compare");
  Expect(frame(2, {draw(2, row_two), draw(1, row_one)}, false, {}).empty(),
         "the same draws in another order are the same picture to the check");
  Expect(frame(3, {draw(1, row_one), draw(3, row_two)}, false, {row_two}).empty(),
         "a draw that changed inside the damage is repainted");
  const std::vector<workspace::StaleRowKey> stale = frame(4, {draw(1, row_one), draw(4, row_two)}, false, {row_one});
  Expect(stale.size() == 2, "a draw that came and the one it replaced are both outside the damage");
  if (!stale.empty()) {
    const std::string described = workspace::DescribeStaleRowKey(stale[0]);
    Expect(described.find("surface=pane") != std::string::npos && described.find("probe") != std::string::npos &&
               described.find("10,38") != std::string::npos,
           "the report names the surface, the draw and the pixels left out: " + described);
  }
  Expect(frame(5, {draw(1, row_one), draw(5, row_two)}, false,
               {SDL_FRect{10, 38, 60, 18}, SDL_FRect{70, 38, 40, 18}})
             .empty(),
         "two damage rects that cover a draw between them cover it");
  Expect(frame(6, {draw(1, row_one), draw(6, row_two)}, false, {SDL_FRect{10, 38, 60, 18}}).size() == 2,
         "a damage rect that covers part of a changed draw leaves the rest stale");
  Expect(frame(7, {draw(7, row_one), draw(8, row_two)}, true, {}).empty(), "a full frame repaints everything");
  Expect(frame(9, {draw(9, row_one)}, false, {}).empty(), "a pane that skipped a frame starts over");
  Expect(frame(10, {draw(9, row_one)}, false, {}).empty(), "and a settled pane derives nothing and reports nothing");

  const SDL_FRect pane_line{973, 94, 68, 1};
  const std::vector<SDL_FRect> half_pixel_short{SDL_FRect{973, 90, 67.5f, 300}};
  Expect(frame(20, {draw(20, pane_line)}, false, {}).empty(), "a pane that skipped frames starts over");
  Expect(frame(21, {draw(21, pane_line)}, false, half_pixel_short).size() == 2,
         "the control: damage that ends inside a pixel leaves the rest of a draw that fills the pixel");
  Expect(frame(22, {draw(22, pane_line)}, false,
               workspace::DamageAsAFrameClipsIt(half_pixel_short, render::TextClipPadding{}, SDL_FPoint{1.0f, 1.0f}))
             .empty(),
         "damage is judged as the frame clips it: out to whole pixels, so the pixel a fractional pane edge "
         "shares is repainted (soak 0d6dc651e731 at c44b2917a: 68x1 at 973,94 against damage ending at 1040.5)");
  const std::vector<SDL_FRect> zoomed = workspace::DamageAsAFrameClipsIt(
      std::vector<SDL_FRect>{SDL_FRect{121, 461, 742, 35}}, render::TextClipPadding{}, SDL_FPoint{1.25f, 1.25f});
  Expect(zoomed.size() == 1 && zoomed[0].x == 120.0f && zoomed[0].y == 460.0f && zoomed[0].w == 744.0f &&
             zoomed[0].h == 36.0f,
         "at a 1.25 scale a clip grows to the four-unit grid whose lines are device pixels");

  using Fingerprint = editor::EditorRowRecordFingerprint;
  const auto stale_of_a_frame = [&](std::uint64_t id, workspace::FrameRendered rendered) {
    pane.frame = id;
    pane.draws = {draw(id, row_one)};
    workspace::CheckChangedDrawsAreDamaged("pane", false, {}, pane);
    workspace::RowKeyHistory history;
    const std::array<std::size_t, 1> lines{40};
    const std::array<std::uint64_t, 1> key{1};
    Fingerprint before;
    before.parts.fill(7);
    Fingerprint after = before;
    after.parts[Fingerprint::kTextRunColors] = 8;
    workspace::CheckRowKeysAgainstRecords("rows", 1, key, std::array<Fingerprint, 1>{before}, lines, history);
    workspace::CheckRowKeysAgainstRecords("rows", 2, key, std::array<Fingerprint, 1>{after}, lines, history);
    return workspace::TakeStaleRowKeysOfAFrame(rendered);
  };
  const std::vector<workspace::StaleRowKey> in_part = stale_of_a_frame(23, workspace::FrameRendered::InPart);
  Expect(in_part.size() == 3, "a frame rendered in part reports its undamaged draws and its stale key");
  const std::vector<workspace::StaleRowKey> whole = stale_of_a_frame(24, workspace::FrameRendered::Whole);
  Expect(whole.size() == 1 && whole.front().surface == "rows",
         "a frame the app rendered whole -- its scene rebuilt after a resize -- left no pixel stale, so only "
         "the stale key is reported");
  Expect(workspace::TakeStaleRowKeys().empty(), "and nothing is kept for the next frame");
}

void TestAFrameNamesWhereItsDrawsChanged() {
  (void)workspace::TakeStaleRowKeys();
  workspace::ForgetChangedDrawsOfTheFrame();
  const SDL_FRect row_one{10, 20, 100, 18};
  const SDL_FRect row_two{10, 38, 100, 18};
  workspace::RecordedPaneDraws pane;
  const auto frame = [&](std::uint64_t id, std::uint64_t second_row_hash) {
    pane.frame = id;
    pane.draws = {render::RecordedDraw{.hash = 1, .extent = row_one, .what = "probe"},
                  render::RecordedDraw{.hash = second_row_hash, .extent = row_two, .what = "probe"}};
    const std::array<SDL_FRect, 1> damage{row_two};
    workspace::CheckChangedDrawsAreDamaged("pane", false, damage, pane);
    return workspace::ChangedDrawsOfTheFrame();
  };
  Expect(frame(1, 2).empty(), "a first frame has nothing to compare");
  const std::span<const SDL_FRect> changed = frame(2, 3);
  Expect(changed.size() == 2 && std::all_of(changed.begin(), changed.end(), [&](const SDL_FRect& extent) {
           return extent.x == row_two.x && extent.y == row_two.y && extent.w == row_two.w && extent.h == row_two.h;
         }),
         "a frame names the extent of the draw that went and of the one that came, and not the row left alone");
  workspace::ForgetChangedDrawsOfTheFrame();
  Expect(frame(3, 3).empty(), "a frame that draws what the last one drew names nothing");
  Expect(workspace::TakeStaleRowKeys().empty(), "and every changed draw here was inside its damage");
}

void TestARowWhoseRecordChangedUnderAnUnchangedKeyIsReported() {
  using Fingerprint = editor::EditorRowRecordFingerprint;
  (void)workspace::TakeStaleRowKeys();
  const auto record = [](std::uint64_t text, std::uint64_t carets) {
    Fingerprint fingerprint;
    fingerprint.parts.fill(7);
    fingerprint.parts[Fingerprint::kTextRunColors] = text;
    fingerprint.parts[Fingerprint::kCarets] = carets;
    return fingerprint;
  };
  const std::array<std::size_t, 3> lines{40, 41, 42};
  const workspace::RowKeyVerificationCounts before = workspace::RowKeyVerificationTotals();
  workspace::RowKeyHistory history;
  const std::array<std::uint64_t, 3> first_keys{1, 2, 3};
  const std::array<Fingerprint, 3> first_records{record(10, 20), record(11, 21), record(12, 22)};
  workspace::CheckRowKeysAgainstRecords("pane", 1, first_keys, first_records, lines, history);
  Expect(workspace::TakeStaleRowKeys().empty(), "a first frame has nothing to compare with");
  Expect(workspace::RowKeyVerificationTotals().rows_checked == before.rows_checked, "and checks no row");

  const std::array<std::uint64_t, 3> second_keys{1, 9, 3};
  const std::array<Fingerprint, 3> second_records{record(10, 20), record(99, 21), record(12, 77)};
  workspace::CheckRowKeysAgainstRecords("pane", 2, second_keys, second_records, lines, history);
  const std::vector<workspace::StaleRowKey> stale = workspace::TakeStaleRowKeys();
  Expect(workspace::RowKeyVerificationTotals().rows_checked == before.rows_checked + 3, "every row is compared");
  Expect(stale.size() == 1, "the row whose key followed its record is not reported; the one whose key did not is");
  if (stale.size() == 1) {
    Expect(stale[0].row == 2 && stale[0].line == 42 && stale[0].surface == "pane", "the report names the row");
    Expect(stale[0].part == editor::EditorRowRecordPartName(Fingerprint::kCarets), "and the part that changed");
    Expect(workspace::DescribeStaleRowKey(stale[0]).find("line=42") != std::string::npos, "in its description");
  }

  const std::array<std::uint64_t, 3> third_keys{5, 9, 3};
  workspace::CheckRowKeysAgainstRecords("pane", 3, third_keys, second_records, lines, history);
  Expect(workspace::TakeStaleRowKeys().empty(), "a key that changed for an unchanged record is not a stale key");
  Expect(workspace::RowKeyVerificationTotals().keys_changed_for_nothing == before.keys_changed_for_nothing + 1,
         "it is counted as damage that painted nothing new");

  const std::array<std::uint64_t, 1> shorter_keys{5};
  const std::array<Fingerprint, 1> shorter_records{record(1, 1)};
  workspace::CheckRowKeysAgainstRecords("pane", 4, shorter_keys, shorter_records, lines, history);
  Expect(workspace::TakeStaleRowKeys().size() == 1, "a pane that lost rows still compares the rows it kept");
  Expect(history.keys.size() == 1 && history.records.size() == 1, "and remembers only the rows it has");
}

}

void RegisterDerivedDamageTests(std::vector<TestCase>& tests) {
  AddTest(tests, "DerivedDamage/RepaintsWhatChanged", TestDerivedDamageRepaintsWhatChanged);
  AddTest(tests, "DerivedDamage/CoalescesScatteredChangesInASurface",
          TestDerivedDamageCoalescesScatteredChangesInASurface);
  AddTest(tests, "DerivedDamage/PaintFingerprintFoldsEveryValue", TestPaintFingerprintFoldsEveryValue);
  AddTest(tests, "DerivedDamage/PaintFingerprintKeepsNearbyInputsApart", TestPaintFingerprintKeepsNearbyInputsApart);
  AddTest(tests, "DerivedDamage/AStatusBarSegmentsFingerprintCoversWhatItPaints",
          TestAStatusBarSegmentsFingerprintCoversWhatItPaints);
  AddTest(tests, "DerivedDamage/ARowRecordsFingerprintCoversEveryFieldItDraws",
          TestARowRecordsFingerprintCoversEveryFieldItDraws);
  AddTest(tests, "DerivedDamage/ADrawRecorderKeepsWhatWouldBeDrawnAndDrawsNothing",
          TestADrawRecorderKeepsWhatWouldBeDrawnAndDrawsNothing);
  AddTest(tests, "DerivedDamage/AChangedDrawOutsideTheFramesDamageIsReported",
          TestAChangedDrawOutsideTheFramesDamageIsReported);
  AddTest(tests, "DerivedDamage/AFrameNamesWhereItsDrawsChanged", TestAFrameNamesWhereItsDrawsChanged);
  AddTest(tests, "DerivedDamage/ARowWhoseRecordChangedUnderAnUnchangedKeyIsReported",
          TestARowWhoseRecordChangedUnderAnUnchangedKeyIsReported);
}

}
