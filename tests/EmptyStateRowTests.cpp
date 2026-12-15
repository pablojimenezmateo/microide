#include "TestSupport.h"
#include "TestSupportSdl.h"

#include "support/SoftwareCanvas.h"

#include "render/PaintElement.h"
#include "render/SurfacePrimitives.h"
#include "render/TextRenderer.h"
#include "render/Theme.h"
#include "workspace/EmptyStateRow.h"
#include "workspace/UiMetrics.h"
#include "workspace/render/EmptyStateRowPaint.h"

#include <SDL3/SDL.h>

#include <string>
#include <vector>

namespace microide::tests {
namespace {

using workspace::ActionId;
using workspace::EmptyStateAction;
using workspace::EmptyStateRow;
using workspace::EmptyStateRowLayout;

constexpr SDL_FRect kArea{10.0f, 40.0f, 300.0f, 200.0f};

EmptyStateRow RowWithAction() {
  return EmptyStateRow{.sentence = "No tests discovered.",
                       .sentence_width = 140.0f,
                       .action = EmptyStateAction{.action = ActionId::ShowOutput, .label = "Discover", .label_width = 56.0f}};
}

void TestTheActionFollowsTheSentenceOnOneRow() {
  const EmptyStateRow row = RowWithAction();
  const EmptyStateRowLayout layout = workspace::LayOutEmptyStateRow(kArea, row);
  Expect(layout.row.x == kArea.x && layout.row.y == kArea.y && layout.row.w == kArea.w &&
             layout.row.h == workspace::ui::kControlHeight,
         "the row is one control-height line at the top of its area");
  Expect(layout.sentence.x == kArea.x && layout.sentence.w == 140.0f, "the sentence starts the row at its own width");
  Expect(layout.action.has_value() && layout.action->x == kArea.x + 140.0f + workspace::ui::kGapS &&
             layout.action->w == 56.0f + 2.0f * workspace::ui::kGapL && layout.action->y == layout.row.y,
         "the action follows the sentence as a padded text action on the same line");
}

void TestANarrowRowDropsTheActionBeforeTheSentence() {
  const EmptyStateRow row = RowWithAction();
  const EmptyStateRowLayout tight =
      workspace::LayOutEmptyStateRow(SDL_FRect{kArea.x, kArea.y, 120.0f, kArea.h}, row);
  Expect(tight.action.has_value() && tight.sentence.w == 120.0f - (56.0f + 2.0f * workspace::ui::kGapL) -
                                                             workspace::ui::kGapS,
         "a row with room for the action truncates the sentence, not the action");
  const EmptyStateRowLayout narrow =
      workspace::LayOutEmptyStateRow(SDL_FRect{kArea.x, kArea.y, 60.0f, kArea.h}, row);
  Expect(!narrow.action.has_value() && narrow.sentence.w == 60.0f,
         "a row too narrow for the action keeps only the sentence");
  const EmptyStateRowLayout plain =
      workspace::LayOutEmptyStateRow(kArea, EmptyStateRow{.sentence = "No problems.", .sentence_width = 90.0f});
  Expect(!plain.action.has_value(), "a row without an action lays out none");
}

void TestTheActionIsHitOnlyInsideItsRect() {
  const EmptyStateRow row = RowWithAction();
  const EmptyStateRowLayout layout = workspace::LayOutEmptyStateRow(kArea, row);
  const SDL_FPoint inside{layout.action->x + 2.0f, layout.action->y + 2.0f};
  const SDL_FPoint on_sentence{layout.sentence.x + 2.0f, layout.sentence.y + 2.0f};
  Expect(workspace::EmptyStateActionAt(layout, row, inside) == ActionId::ShowOutput, "a click on the action runs it");
  Expect(!workspace::EmptyStateActionAt(layout, row, on_sentence).has_value(), "a click on the sentence runs nothing");
}

void TestARowShorterThanALineLaysOutNothing() {
  EmptyStateRow row = RowWithAction();
  row.line_height = 18.0f;
  const EmptyStateRowLayout thin = workspace::LayOutEmptyStateRow(SDL_FRect{kArea.x, kArea.y, kArea.w, 0.14f}, row);
  Expect(thin.row.w == 0.0f && thin.row.h == 0.0f && !thin.action.has_value(),
         "an area thinner than a line of text holds no row and no action");
  Expect(!workspace::EmptyStateActionAt(thin, row, SDL_FPoint{kArea.x + 150.0f, kArea.y}).has_value(),
         "and nothing there can be clicked");
  const EmptyStateRowLayout fits = workspace::LayOutEmptyStateRow(SDL_FRect{kArea.x, kArea.y, kArea.w, 18.0f}, row);
  Expect(fits.row.h == 18.0f && fits.action.has_value(), "an area one line tall holds the row");
}

void TestALineTallerThanAControlGivesTheRowItsHeight() {
  EmptyStateRow row = RowWithAction();
  row.line_height = workspace::ui::kControlHeight + 6.0f;
  const EmptyStateRowLayout layout = workspace::LayOutEmptyStateRow(kArea, row);
  Expect(layout.row.h == row.line_height && layout.sentence.h == row.line_height,
         "a large font's line sets the row height, so its text stays inside the row");
}

void TestAThinAreaPaintsNoTextOutsideItsRow() {
  EnsureDummySdlVideoInitialized();
  SoftwareCanvas canvas(340, 80);
  const render::Theme theme = render::MakeDefaultTheme();
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer(), 1.0f, 1.0f);
  EmptyStateRow row = RowWithAction();
  row.sentence_width = text.MeasureWidth(row.sentence);
  row.action->label_width = text.MeasureWidth(row.action->label);
  row.line_height = text.LineHeight();
  const bool recording = render::PaintOverrunRecordingEnabled();
  render::SetPaintOverrunRecording(true);
  (void)render::TakePaintOverruns();
  const EmptyStateRowLayout layout = workspace::LayOutEmptyStateRow(SDL_FRect{50.0f, 36.0f, 228.0f, 0.139f}, row);
  workspace::PaintEmptyStateRow(canvas.renderer(), theme, text, layout, row, false, theme.window_background);
  const std::vector<render::PaintOverrun> overruns = render::TakePaintOverruns();
  render::SetPaintOverrunRecording(recording);
  Expect(overruns.empty(), "a row squeezed below a line of text draws nothing outside its element (soak 79f83fc2e3ae)");
}

bool AnyPixel(const SoftwareCanvas& canvas, int width, int height, bool (*matches)(SDL_Color)) {
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      if (matches(canvas.PixelAt(x, y))) {
        return true;
      }
    }
  }
  return false;
}

void TestTheRowPaintsInTheSecondaryToneNeverAnErrorTone() {
  EnsureDummySdlVideoInitialized();
  constexpr int kWidth = 340;
  constexpr int kHeight = 80;
  SoftwareCanvas canvas(kWidth, kHeight);
  render::Theme theme = render::MakeDefaultTheme();
  const SDL_Color black{0, 0, 0, 255};
  theme.text_secondary = SDL_Color{0, 255, 0, 255};
  theme.accent = SDL_Color{0, 0, 255, 255};
  theme.row_highlight = black;
  theme.diff_deleted = SDL_Color{255, 0, 0, 255};
  theme.diagnostic_error = SDL_Color{255, 0, 0, 255};
  render::TextRenderer text;
  text.EnsureInitialized(canvas.renderer(), 1.0f, 1.0f);
  render::FillRect(canvas.renderer(), SDL_FRect{0.0f, 0.0f, kWidth, kHeight}, black);
  EmptyStateRow row = RowWithAction();
  row.sentence_width = text.MeasureWidth(row.sentence);
  row.action->label_width = text.MeasureWidth(row.action->label);
  const EmptyStateRowLayout layout = workspace::LayOutEmptyStateRow(SDL_FRect{10.0f, 10.0f, 320.0f, 60.0f}, row);
  workspace::PaintEmptyStateRow(canvas.renderer(), theme, text, layout, row, true, black);
  Expect(AnyPixel(canvas, kWidth, kHeight, [](SDL_Color p) { return p.g > 160 && p.r == 0 && p.b == 0; }),
         "the sentence is drawn in the secondary text tone");
  Expect(AnyPixel(canvas, kWidth, kHeight, [](SDL_Color p) { return p.b > 160 && p.r == 0 && p.g == 0; }),
         "the action is drawn as a plain text action in the accent");
  Expect(!AnyPixel(canvas, kWidth, kHeight, [](SDL_Color p) { return p.r > 0; }),
         "an empty state never paints in an error tone");
}

}

void RegisterEmptyStateRowTests(std::vector<TestCase>& tests) {
  AddTest(tests, "EmptyStateRow/TheActionFollowsTheSentenceOnOneRow", TestTheActionFollowsTheSentenceOnOneRow);
  AddTest(tests, "EmptyStateRow/ANarrowRowDropsTheActionBeforeTheSentence",
          TestANarrowRowDropsTheActionBeforeTheSentence);
  AddTest(tests, "EmptyStateRow/TheActionIsHitOnlyInsideItsRect", TestTheActionIsHitOnlyInsideItsRect);
  AddTest(tests, "EmptyStateRow/ARowShorterThanALineLaysOutNothing", TestARowShorterThanALineLaysOutNothing);
  AddTest(tests, "EmptyStateRow/ALineTallerThanAControlGivesTheRowItsHeight",
          TestALineTallerThanAControlGivesTheRowItsHeight);
  AddTest(tests, "EmptyStateRow/AThinAreaPaintsNoTextOutsideItsRow", TestAThinAreaPaintsNoTextOutsideItsRow);
  AddTest(tests, "EmptyStateRow/TheRowPaintsInTheSecondaryToneNeverAnErrorTone",
          TestTheRowPaintsInTheSecondaryToneNeverAnErrorTone);
}

}
