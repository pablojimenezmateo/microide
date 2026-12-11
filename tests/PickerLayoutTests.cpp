#include "TestSupport.h"

#include "workspace/PickerLayout.h"
#include "workspace/UiMetrics.h"
#include "workspace/WorkspaceLayout.h"

#include <cmath>
#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::ComputeLayout;
using microide::workspace::kPickerMaxRows;
using microide::workspace::kPickerRowStep;
using microide::workspace::LayoutPicker;
using microide::workspace::LayoutPickerList;
using microide::workspace::PickerAnchorRect;
using microide::workspace::PickerCardRect;
using microide::workspace::WorkspaceLayout;
namespace ui = microide::workspace::ui;

std::string Describe(const SDL_FRect& rect) {
  return std::to_string(rect.x) + "," + std::to_string(rect.y) + " " + std::to_string(rect.w) + "x" +
         std::to_string(rect.h);
}

bool SameRect(const SDL_FRect& a, const SDL_FRect& b) {
  return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

WorkspaceLayout WindowWithPanel(float width, float height, float panel_share) {
  return ComputeLayout(width, height, true, panel_share > 0.0f, 280.0f, height * panel_share, {}, true);
}

void TestTheBottomPanelDoesNotMoveThePicker() {
  const WorkspaceLayout closed = WindowWithPanel(1280.0f, 800.0f, 0.0f);
  const WorkspaceLayout half = WindowWithPanel(1280.0f, 800.0f, 0.5f);
  Expect(half.bottom_panel.h > 0.0f, "the fixture opens the bottom panel");
  const SDL_FRect at_zero = PickerCardRect(PickerAnchorRect(closed), 40);
  const SDL_FRect at_half = PickerCardRect(PickerAnchorRect(half), 40);
  Expect(SameRect(at_zero, at_half),
         "the picker keeps its rect with the panel at 0 % (" + Describe(at_zero) + ") and 50 % (" +
             Describe(at_half) + ")");
  const auto list = LayoutPickerList(at_half, 40, 0);
  Expect(list.visible_rows == static_cast<int>(kPickerMaxRows),
         "forty matches show twelve rows, got " + std::to_string(list.visible_rows));
  Expect(list.max_scroll == 40 - static_cast<int>(kPickerMaxRows), "the rest scrolls");
  Expect(LayoutPickerList(PickerCardRect(PickerAnchorRect(closed), 3), 3, 0).visible_rows == 3,
         "three matches show three rows with no room to spare");
}

void TestThePickerAnchorsBelowTheMenuBar() {
  const WorkspaceLayout layout = WindowWithPanel(1280.0f, 800.0f, 0.0f);
  const SDL_FRect anchor = PickerAnchorRect(layout);
  Expect(anchor.y == layout.menu_bar.y + layout.menu_bar.h, "the anchor starts under the menu bar");
  Expect(anchor.y + anchor.h <= layout.status_bar.y, "the anchor ends above the status bar");
  const SDL_FRect card = PickerCardRect(anchor, 3);
  Expect(card.y > anchor.y && card.y - anchor.y <= ui::kGapL, "the card hangs just under the menu bar");
  Expect(std::fabs(card.x + card.w * 0.5f - (layout.full.x + layout.full.w * 0.5f)) <= 1.0f,
         "the card is centred in the window, got " + Describe(card));
}

void TestThePickerWidthIsClamped() {
  struct Case {
    float window_width;
    float expected;
  };
  for (const Case c : {Case{800.0f, ui::kPickerMinWidth}, Case{1280.0f, 640.0f},
                       Case{2400.0f, ui::kPickerMaxWidth}}) {
    const SDL_FRect card = PickerCardRect(PickerAnchorRect(WindowWithPanel(c.window_width, 800.0f, 0.0f)), 5);
    Expect(card.w == c.expected, "a " + std::to_string(c.window_width) + " px window gets a " +
                                     std::to_string(c.expected) + " px picker, got " + Describe(card));
  }
  const SDL_FRect anchor{0.0f, 30.0f, 400.0f, 500.0f};
  const SDL_FRect cramped = PickerCardRect(anchor, 5);
  Expect(cramped.x >= anchor.x && cramped.x + cramped.w <= anchor.x + anchor.w,
         "a window narrower than the minimum keeps the picker inside it, got " + Describe(cramped));
}

void TestThePickerFitsItsRows() {
  const SDL_FRect anchor{0.0f, 30.0f, 1280.0f, 760.0f};
  const SDL_FRect three = PickerCardRect(anchor, 3);
  const SDL_FRect five = PickerCardRect(anchor, 5);
  Expect(std::fabs(five.h - three.h - 2.0f * kPickerRowStep) < 0.5f, "each row adds one row step");
  Expect(SameRect(PickerCardRect(anchor, 0), PickerCardRect(anchor, 1)),
         "an empty picker keeps one row for its empty state");
  Expect(SameRect(PickerCardRect(anchor, kPickerMaxRows), PickerCardRect(anchor, 500)),
         "past twelve rows the list scrolls instead of growing");
  const SDL_FRect short_anchor{0.0f, 30.0f, 1280.0f, 120.0f};
  const SDL_FRect squeezed = PickerCardRect(short_anchor, 40);
  Expect(squeezed.y + squeezed.h <= short_anchor.y + short_anchor.h,
         "a short window keeps the picker inside it, got " + Describe(squeezed));
}

void TestTheHeaderHoldsTheInputAndTheCount() {
  const SDL_FRect card{100.0f, 40.0f, 640.0f, 300.0f};
  const auto picker = LayoutPicker(card, 80.0f);
  Expect(picker.input.y >= picker.header.y && picker.input.y + picker.input.h <= picker.header.y + picker.header.h,
         "the input sits in the header row");
  Expect(picker.count.y == picker.header.y && picker.count.h == picker.header.h, "the count shares the header row");
  Expect(picker.input.x + picker.input.w < picker.count.x, "the input stops before the count");
  Expect(picker.count.x + picker.count.w <= card.x + card.w, "the count ends inside the card");
  Expect(picker.list_y >= picker.header.y + picker.header.h, "the rows start under the header");
  const auto no_count = LayoutPicker(card, 0.0f);
  Expect(no_count.count.w == 0.0f && no_count.input.w == picker.header.w,
         "without a count the input takes the whole header");
}

}

void RegisterPickerLayoutTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PickerLayout/TheBottomPanelDoesNotMoveThePicker", TestTheBottomPanelDoesNotMoveThePicker);
  AddTest(tests, "PickerLayout/ThePickerAnchorsBelowTheMenuBar", TestThePickerAnchorsBelowTheMenuBar);
  AddTest(tests, "PickerLayout/ThePickerWidthIsClamped", TestThePickerWidthIsClamped);
  AddTest(tests, "PickerLayout/ThePickerFitsItsRows", TestThePickerFitsItsRows);
  AddTest(tests, "PickerLayout/TheHeaderHoldsTheInputAndTheCount", TestTheHeaderHoldsTheInputAndTheCount);
}

}
