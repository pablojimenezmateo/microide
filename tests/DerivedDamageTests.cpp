#include "TestSupport.h"

#include "workspace/render/DerivedDamage.h"
#include "workspace/render/PreparedFrameState.h"

#include <cstdint>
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
  const Segment base{.row = SDL_FRect{1, 2, 30, 18}, .text = "Ln 1, Col 1", .color = SDL_Color{200, 200, 200, 255},
                     .hovered = false};
  const std::uint64_t reference = workspace::FingerprintOf(base, background);
  Segment changed = base;
  changed.row.x = 2;
  Expect(workspace::FingerprintOf(changed, background) != reference, "the row");
  changed = base;
  changed.text = "Ln 1, Col 2";
  Expect(workspace::FingerprintOf(changed, background) != reference, "the text");
  changed = base;
  changed.color.r = 201;
  Expect(workspace::FingerprintOf(changed, background) != reference, "the color");
  changed = base;
  changed.hovered = true;
  Expect(workspace::FingerprintOf(changed, background) != reference, "the hover");
  Expect(workspace::FingerprintOf(base, SDL_Color{11, 10, 10, 255}) != reference, "the background");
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
}

}
