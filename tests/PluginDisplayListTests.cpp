#include "TestSupport.h"

#include "render/PluginDisplayList.h"

#include <cmath>
#include <limits>
#include <string>

namespace microide::tests {
namespace {

using microide::render::ComputeDisplayListHash;
using microide::render::DisplayOp;
using microide::render::DrawOp;
using microide::render::PluginDisplayList;
using microide::render::ValidateDisplayList;

PluginDisplayList RectList() {
  PluginDisplayList list;
  list.ops.push_back(DisplayOp{.op = DrawOp::Rect,
                               .rect = SDL_FRect{0, 0, 10, 10},
                               .color = SDL_Color{1, 2, 3, 255}});
  list.content_width = 10;
  list.content_height = 10;
  return list;
}

void TestCoordinatesBeyondTheDrawableRangeAreRejected() {
  for (const float huge : {1.0e30f, -1.0e30f, 3.0e9f}) {
    for (int field = 0; field < 4; ++field) {
      PluginDisplayList list = RectList();
      float* fields[] = {&list.ops[0].rect.x, &list.ops[0].rect.y, &list.ops[0].rect.w, &list.ops[0].rect.h};
      *fields[field] = huge;
      std::string error;
      Expect(!ValidateDisplayList(list, &error),
             "a rectangle field of " + std::to_string(huge) + " is no drawable coordinate (field " +
                 std::to_string(field) + ")");
    }
    PluginDisplayList line = RectList();
    line.ops[0].op = DrawOp::Line;
    line.ops[0].rect.w = huge;
    Expect(!ValidateDisplayList(line, nullptr), "a line may not end beyond the drawable range");
    PluginDisplayList polyline = RectList();
    polyline.point_arena = {SDL_FPoint{0.0f, 0.0f}, SDL_FPoint{huge, 1.0f}};
    polyline.ops[0] = DisplayOp{.op = DrawOp::Polyline, .data_offset = 0, .data_count = 2};
    Expect(!ValidateDisplayList(polyline, nullptr), "a polyline point may not lie beyond the drawable range");
    PluginDisplayList wide = RectList();
    wide.content_width = std::abs(huge);
    Expect(!ValidateDisplayList(wide, nullptr), "content may not be wider than the drawable range");
  }
  PluginDisplayList edge = RectList();
  edge.ops[0].rect = SDL_FRect{-render::kMaxDisplayCoordinate, render::kMaxDisplayCoordinate, 10.0f, 10.0f};
  Expect(ValidateDisplayList(edge, nullptr), "a coordinate at the limit is still drawable");
}

void TestValidListPasses() {
  PluginDisplayList list = RectList();
  list.text_arena = "hello";
  list.ops.push_back(DisplayOp{.op = DrawOp::Text, .data_offset = 0, .data_count = 5});
  std::string error;
  Expect(ValidateDisplayList(list, &error), "a well-formed display list should validate");
  Expect(error.empty(), "no error on a valid list");
}

void TestTextOpOutOfBoundsFails() {
  PluginDisplayList list;
  list.text_arena = "abc";
  list.ops.push_back(DisplayOp{.op = DrawOp::Text, .data_offset = 1, .data_count = 5});
  std::string error;
  Expect(!ValidateDisplayList(list, &error), "a text op past the arena must be rejected");
  Expect(!error.empty(), "rejection should report a reason");
}

void TestEmptyTextOpOutOfBoundsOffsetFails() {
  PluginDisplayList list;
  list.text_arena = "abc";
  list.ops.push_back(DisplayOp{.op = DrawOp::Text, .data_offset = 9999, .data_count = 0});
  std::string error;
  Expect(!ValidateDisplayList(list, &error),
         "an empty text op with an out-of-range offset must be rejected");
  Expect(!error.empty(), "rejection should report a reason");
}

void TestEmptyTextOpAtArenaEndPasses() {
  PluginDisplayList list;
  list.content_width = 1;
  list.content_height = 1;
  list.text_arena = "abc";
  list.ops.push_back(DisplayOp{.op = DrawOp::Text, .data_offset = 3, .data_count = 0});
  std::string error;
  Expect(ValidateDisplayList(list, &error),
         "an empty text op at the arena end should validate");
}

void TestPolylineNeedsTwoPoints() {
  PluginDisplayList list;
  list.point_arena.push_back(SDL_FPoint{0, 0});
  list.ops.push_back(DisplayOp{.op = DrawOp::Polyline, .data_offset = 0, .data_count = 1});
  std::string error;
  Expect(!ValidateDisplayList(list, &error), "a one-point polyline must be rejected");
}

void TestPolylineOutOfBoundsFails() {
  PluginDisplayList list;
  list.point_arena.push_back(SDL_FPoint{0, 0});
  list.point_arena.push_back(SDL_FPoint{1, 1});
  list.ops.push_back(DisplayOp{.op = DrawOp::Polyline, .data_offset = 1, .data_count = 2});
  std::string error;
  Expect(!ValidateDisplayList(list, &error), "a polyline past the point arena must be rejected");
}

void TestImageOpOutOfBoundsFails() {
  PluginDisplayList list;
  list.ops.push_back(DisplayOp{.op = DrawOp::Image, .data_offset = 0});
  std::string error;
  Expect(!ValidateDisplayList(list, &error),
         "an image op with no registered handle must be rejected");
}

void TestUnbalancedClipFails() {
  PluginDisplayList push_only;
  push_only.ops.push_back(DisplayOp{.op = DrawOp::ClipPush, .rect = SDL_FRect{0, 0, 5, 5}});
  std::string error;
  Expect(!ValidateDisplayList(push_only, &error), "an unbalanced clip push must be rejected");

  PluginDisplayList pop_only;
  pop_only.ops.push_back(DisplayOp{.op = DrawOp::ClipPop});
  Expect(!ValidateDisplayList(pop_only, &error), "an unbalanced clip pop must be rejected");
}

void TestBalancedClipPasses() {
  PluginDisplayList list;
  list.ops.push_back(DisplayOp{.op = DrawOp::ClipPush, .rect = SDL_FRect{0, 0, 5, 5}});
  list.ops.push_back(DisplayOp{.op = DrawOp::Rect, .rect = SDL_FRect{0, 0, 2, 2}});
  list.ops.push_back(DisplayOp{.op = DrawOp::ClipPop});
  std::string error;
  Expect(ValidateDisplayList(list, &error), "a balanced clip pair should validate");
}

void TestHashIsStableAndSensitive() {
  const PluginDisplayList a = RectList();
  const PluginDisplayList b = RectList();
  Expect(ComputeDisplayListHash(a) == ComputeDisplayListHash(b),
         "identical lists hash identically");

  PluginDisplayList c = RectList();
  c.ops[0].color.r = 99;
  Expect(ComputeDisplayListHash(a) != ComputeDisplayListHash(c),
         "a color change should change the hash");

  PluginDisplayList d = RectList();
  d.content_height = 11;
  Expect(ComputeDisplayListHash(a) != ComputeDisplayListHash(d),
         "an intrinsic-size change should change the hash");
}

}

void TestNonFiniteRectRejected() {
  PluginDisplayList list;
  list.ops.push_back(DisplayOp{.op = DrawOp::ClipPush,
                               .rect = SDL_FRect{0.0f, 0.0f,
                                                 std::numeric_limits<float>::quiet_NaN(), 10.0f}});
  list.ops.push_back(DisplayOp{.op = DrawOp::ClipPop});
  std::string error;
  Expect(!ValidateDisplayList(list, &error), "a non-finite rectangle must be rejected");
  Expect(!error.empty(), "rejection should report a reason");
}

void TestNonFinitePolylinePointRejected() {
  PluginDisplayList list;
  list.point_arena.push_back(SDL_FPoint{0.0f, 0.0f});
  list.point_arena.push_back(SDL_FPoint{std::numeric_limits<float>::infinity(), 1.0f});
  list.ops.push_back(DisplayOp{.op = DrawOp::Polyline, .data_offset = 0, .data_count = 2});
  std::string error;
  Expect(!ValidateDisplayList(list, &error), "a non-finite polyline point must be rejected");
  Expect(!error.empty(), "rejection should report a reason");
}

void TestNonFiniteContentDimensionRejected() {
  PluginDisplayList list;
  list.content_width = std::numeric_limits<float>::quiet_NaN();
  list.content_height = 10.0f;
  std::string error;
  Expect(!ValidateDisplayList(list, &error), "a NaN content dimension must be rejected");
  Expect(!error.empty(), "rejection should report a reason");

  PluginDisplayList negative;
  negative.content_width = 10.0f;
  negative.content_height = -1.0f;
  Expect(!ValidateDisplayList(negative, &error), "a negative content dimension must be rejected");
}

void RegisterPluginDisplayListTests(std::vector<TestCase>& tests) {
  AddTest(tests, "PluginDisplayList/NonFiniteContentDimensionRejected",
          TestNonFiniteContentDimensionRejected);
  AddTest(tests, "PluginDisplayList/NonFiniteRectRejected", TestNonFiniteRectRejected);
  AddTest(tests, "PluginDisplayList/CoordinatesBeyondTheDrawableRangeAreRejected",
          TestCoordinatesBeyondTheDrawableRangeAreRejected);
  AddTest(tests, "PluginDisplayList/NonFinitePolylinePointRejected",
          TestNonFinitePolylinePointRejected);
  AddTest(tests, "PluginDisplayList/ValidListPasses", TestValidListPasses);
  AddTest(tests, "PluginDisplayList/TextOpOutOfBoundsFails", TestTextOpOutOfBoundsFails);
  AddTest(tests, "PluginDisplayList/EmptyTextOpOutOfBoundsOffsetFails",
          TestEmptyTextOpOutOfBoundsOffsetFails);
  AddTest(tests, "PluginDisplayList/EmptyTextOpAtArenaEndPasses",
          TestEmptyTextOpAtArenaEndPasses);
  AddTest(tests, "PluginDisplayList/PolylineNeedsTwoPoints", TestPolylineNeedsTwoPoints);
  AddTest(tests, "PluginDisplayList/PolylineOutOfBoundsFails", TestPolylineOutOfBoundsFails);
  AddTest(tests, "PluginDisplayList/ImageOpOutOfBoundsFails", TestImageOpOutOfBoundsFails);
  AddTest(tests, "PluginDisplayList/UnbalancedClipFails", TestUnbalancedClipFails);
  AddTest(tests, "PluginDisplayList/BalancedClipPasses", TestBalancedClipPasses);
  AddTest(tests, "PluginDisplayList/HashIsStableAndSensitive", TestHashIsStableAndSensitive);
}

}
