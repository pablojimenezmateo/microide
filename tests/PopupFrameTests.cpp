#include "TestSupport.h"

#include "workspace/PopupFrame.h"

#include <string>
#include <vector>

namespace microide::tests {
namespace {

using microide::workspace::CaretListPopupRect;
using microide::workspace::kPopupAnchorGap;
using microide::workspace::kPopupEdgeMargin;
using microide::workspace::PlacePopup;
using microide::workspace::PlacePopupClearOfAnchor;
using microide::workspace::PopupMaxWidth;
using microide::workspace::PopupSide;

constexpr SDL_FRect kBounds{100.0f, 50.0f, 800.0f, 600.0f};

void TestAPopupHangsBelowItsTarget() {
  const SDL_FRect anchor{200.0f, 100.0f, 40.0f, 18.0f};
  const auto placed = PlacePopup(anchor, 300.0f, 120.0f, kBounds);
  Expect(placed.side == PopupSide::Below, "with room below, a popup hangs below its target");
  Expect(placed.rect.x == anchor.x && placed.rect.y == anchor.y + anchor.h + kPopupAnchorGap,
         "its left edge at the target's, just under it");
  Expect(placed.rect.w == 300.0f && placed.rect.h == 120.0f, "at the size it asked for");
}

void TestAPopupFlipsAboveAtTheBottomEdge() {
  const SDL_FRect anchor{200.0f, 600.0f, 40.0f, 18.0f};
  const auto placed = PlacePopup(anchor, 300.0f, 120.0f, kBounds);
  Expect(placed.side == PopupSide::Above, "with no room below, it flips above");
  Expect(placed.rect.y + placed.rect.h == anchor.y - kPopupAnchorGap, "its bottom just over the target");
  Expect(placed.rect.y >= kBounds.y + kPopupEdgeMargin, "inside the bounds");
}

void TestAPopupPreferringAboveFlipsBelowAtTheTopEdge() {
  const SDL_FRect anchor{200.0f, 70.0f, 40.0f, 18.0f};
  const auto placed = PlacePopup(anchor, 300.0f, 120.0f, kBounds, PopupSide::Above);
  Expect(placed.side == PopupSide::Below && placed.rect.y >= anchor.y + anchor.h,
         "a popup that prefers above flips below when the top has no room, never covering its target");
  const auto room = PlacePopup(SDL_FRect{200.0f, 400.0f, 40.0f, 18.0f}, 300.0f, 120.0f, kBounds, PopupSide::Above);
  Expect(room.side == PopupSide::Above && room.rect.y + room.rect.h <= 400.0f, "and stays above with room");
}

void TestAPopupShiftsLeftAtTheRightEdge() {
  const SDL_FRect anchor{820.0f, 100.0f, 40.0f, 18.0f};
  const auto placed = PlacePopup(anchor, 300.0f, 120.0f, kBounds);
  Expect(placed.rect.x + placed.rect.w == kBounds.x + kBounds.w - kPopupEdgeMargin,
         "at the right edge its right side meets the margin");
  Expect(placed.rect.w == 300.0f, "and it keeps its width");
  const auto wide = PlacePopup(anchor, 2000.0f, 120.0f, kBounds);
  Expect(wide.rect.x == kBounds.x + kPopupEdgeMargin && wide.rect.w == kBounds.w - 2.0f * kPopupEdgeMargin,
         "a popup wider than the bounds is cut to them");
}

void TestNoRoomEitherSideTakesTheRoomierOneAndStaysInside() {
  const SDL_FRect tight{0.0f, 0.0f, 400.0f, 200.0f};
  const auto placed = PlacePopup(SDL_FRect{10.0f, 150.0f, 40.0f, 18.0f}, 200.0f, 160.0f, tight);
  Expect(placed.side == PopupSide::Above, "with room on neither side, the roomier side wins");
  Expect(placed.rect.y >= tight.y + kPopupEdgeMargin &&
             placed.rect.y + placed.rect.h <= tight.y + tight.h - kPopupEdgeMargin,
         "and the popup stays inside the bounds");
}

void TestAPopupClearOfItsAnchorNeverCoversIt() {
  const SDL_FRect tight{100.0f, 50.0f, 800.0f, 200.0f};
  for (const float line_y : {60.0f, 120.0f, 220.0f}) {
    const SDL_FRect anchor{300.0f, line_y, 2.0f, 18.0f};
    for (const PopupSide preferred : {PopupSide::Above, PopupSide::Below}) {
      const auto placed = PlacePopupClearOfAnchor(anchor, 300.0f, 400.0f, tight, preferred);
      const SDL_FRect& r = placed.rect;
      Expect(r.y + r.h <= anchor.y || r.y >= anchor.y + anchor.h,
             "a popup taller than either side is cut to the side's room, never over the line at y=" +
                 std::to_string(line_y));
      Expect(r.y >= tight.y + kPopupEdgeMargin && r.y + r.h <= tight.y + tight.h - kPopupEdgeMargin,
             "and stays inside the bounds");
    }
  }
  const auto roomy = PlacePopupClearOfAnchor(SDL_FRect{300.0f, 400.0f, 2.0f, 18.0f}, 300.0f, 120.0f, kBounds,
                                             PopupSide::Above);
  Expect(roomy.side == PopupSide::Above && roomy.rect.h == 120.0f &&
             roomy.rect.y + roomy.rect.h == 400.0f - kPopupAnchorGap,
         "with room, it is the plain placement");
}

void TestAPopupIsAtMostSixtyColumnsWide() {
  Expect(PopupMaxWidth(8.0f, kBounds) == 480.0f, "sixty 8 px columns are 480 px");
  Expect(PopupMaxWidth(20.0f, kBounds) == kBounds.w - 2.0f * kPopupEdgeMargin, "and never wider than the bounds");
  const SDL_FRect list = CaretListPopupRect(SDL_FRect{200.0f, 100.0f, 2.0f, 18.0f}, 3, 8.0f, 0.0f, 8.0f,
                                            SDL_FRect{0.0f, 0.0f, 3000.0f, 900.0f});
  Expect(list.w <= 480.0f, "a caret list on a wide editor is capped at sixty columns");
}

}

void RegisterPopupFrameTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PopupFrame/APopupHangsBelowItsTarget", TestAPopupHangsBelowItsTarget);
  AddTest(tests, "PopupFrame/APopupClearOfItsAnchorNeverCoversIt", TestAPopupClearOfItsAnchorNeverCoversIt);
  AddTest(tests, "PopupFrame/APopupFlipsAboveAtTheBottomEdge", TestAPopupFlipsAboveAtTheBottomEdge);
  AddTest(tests, "PopupFrame/APopupPreferringAboveFlipsBelowAtTheTopEdge",
          TestAPopupPreferringAboveFlipsBelowAtTheTopEdge);
  AddTest(tests, "PopupFrame/APopupShiftsLeftAtTheRightEdge", TestAPopupShiftsLeftAtTheRightEdge);
  AddTest(tests, "PopupFrame/NoRoomEitherSideTakesTheRoomierOneAndStaysInside",
          TestNoRoomEitherSideTakesTheRoomierOneAndStaysInside);
  AddTest(tests, "PopupFrame/APopupIsAtMostSixtyColumnsWide", TestAPopupIsAtMostSixtyColumnsWide);
}

}
