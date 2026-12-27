#include "TestSupport.h"

#include <algorithm>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mobile/MobileBridge.h"
#include "mobile/RecordedTerminalHost.h"
#include "mobile/TerminalFrameLayout.h"
#include "mobile/TerminalOnlyLauncher.h"
#include "mobile/TerminalScreen.h"
#include "mobile/Utf16.h"
#include "perf/AllocationCounter.h"
#include "support/PhoneScreenModel.h"
#include "terminal/TerminalHostChannel.h"
#include "util/AnsiPalette.h"
#include "util/FontStyle.h"
#include "util/StringUtil.h"

namespace microide::tests {

namespace {

namespace frame = mobile::frame;
using namespace phone;

constexpr int kRows = 8;
constexpr int kColumns = 40;
constexpr int kPrefetchLines = 500;
constexpr unsigned int kForeground = 0xffddddddu;
constexpr unsigned int kBackground = 0xff10141cu;
constexpr unsigned int kCursor = 0xff4f9cffu;
constexpr int kKeycodeDpadUp = 19;
constexpr int kKeycodeEnter = 66;
constexpr int kKeycodeDpadRight = 22;
constexpr int kKeycodeDpadLeft = 21;
constexpr int kKeycodeTab = 61;
constexpr int kKeycodePageUp = 92;
constexpr int kKeycodeF4 = 134;

void Settle(MiTerminal* terminal, Model& model) {
  while (WokenWithin(terminal, std::chrono::milliseconds(300))) {
    FrameInto(terminal, model);
  }
  FrameInto(terminal, model);
}

bool CursorReaches(MiTerminal* terminal, Model& model, std::int32_t row) {
  return PumpUntil(terminal, model, [row](const Model& m) {
    return m.header[frame::kCursorShown] == 1 && m.header[frame::kCursorRow] == row;
  });
}

constexpr std::string_view kProgramReady = "ready:";

void AwaitTheProgram(MiTerminal* terminal, Model& model) {
  Expect(PumpUntil(terminal, model, [](const Model& m) { return m.RowText(0) == kProgramReady; }),
         [&] { return "the program has set its terminal up and says so: [" + model.RowText(0) + "]"; });
}

std::vector<unsigned int> Palette() {
  std::vector<unsigned int> palette(frame::kPaletteSlots, 0);
  palette[frame::kPaletteForeground] = kForeground;
  palette[frame::kPaletteBackground] = kBackground;
  palette[frame::kPaletteSelection] = 0xb42a5ab0u;
  palette[frame::kPaletteFindMatch] = 0x8f908020u;
  palette[frame::kPaletteFindCurrent] = 0xc8b09020u;
  palette[frame::kPaletteCursor] = kCursor;
  for (std::size_t index = 0; index < util::kDarkAnsiPalette.size(); ++index) {
    const util::Rgba8 color = util::kDarkAnsiPalette[index];
    palette[frame::kPaletteAnsi + index] =
        0xff000000u | static_cast<unsigned int>(color.r) << 16 | static_cast<unsigned int>(color.g) << 8 | color.b;
  }
  return palette;
}

Terminal OpenRecording(const TemporaryDirectory& dir, const std::string& recording, int rows = kRows,
                       int columns = kColumns, const std::string& after = "exec cat",
                       int prefetch_lines = kPrefetchLines) {
  const std::filesystem::path path = dir.path() / "session.rec";
  WriteFile(path, recording);
  Terminal terminal(mi_terminal_open_recording(path.c_str(), "/bin/sh", after.c_str(), rows, columns, prefetch_lines));
  if (terminal != nullptr) {
    const std::vector<unsigned int> palette = Palette();
    mi_terminal_set_palette(terminal.get(), palette.data(), palette.size());
  }
  return terminal;
}

std::string NumberedLines(int count) {
  std::string text;
  for (int line = 1; line <= count; ++line) {
    text += "line " + std::to_string(line) + "\r\n";
  }
  return text;
}

void TestARecordingRendersWithItsColoursWideGlyphsAndCursor() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, "plain \x1b[31mred\x1b[0m \x1b[1mbold\x1b[0m\r\nwide \xe4\xbd\xa0\xe5\xa5\xbd!\r\n$ ");
  Expect(terminal != nullptr, "the recording opens");
  if (terminal == nullptr) {
    return;
  }
  Model model;
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.RowText(2).starts_with("$"); }),
         [&] { return "the recording reaches the screen, row 0 is [" + model.RowText(0) + "]"; });
  const Row& first = model.rows[0];
  Expect(first.Text() == "plain red bold", [&] { return "row 0 reads [" + first.Text() + "]"; });
  const Glyph* red = first.GlyphAt(6);
  const util::Rgba8 ansi_red = util::kDarkAnsiPalette[1];
  const std::int32_t red_argb = static_cast<std::int32_t>(0xff000000u | static_cast<unsigned int>(ansi_red.r) << 16 |
                                                          static_cast<unsigned int>(ansi_red.g) << 8 | ansi_red.b);
  Expect(red != nullptr && red->color == red_argb, "SGR 31 paints in the palette's ANSI red");
  const Glyph* bold = first.GlyphAt(10);
  Expect(bold != nullptr && bold->face == static_cast<std::int32_t>(util::FontStyle::Bold), "SGR 1 is the bold face");
  const Row& wide = model.rows[1];
  const Glyph* ni = nullptr;
  const Glyph* hao = nullptr;
  const Glyph* bang = nullptr;
  for (const Glyph& glyph : wide.glyphs) {
    ni = glyph.text == "\xe4\xbd\xa0" ? &glyph : ni;
    hao = glyph.text == "\xe5\xa5\xbd" ? &glyph : hao;
    bang = glyph.text.find('!') != std::string::npos ? &glyph : bang;
  }
  Expect(ni != nullptr && ni->column == 5 && hao != nullptr && hao->column == 7,
         "each wide glyph is drawn alone at its own column, two cells apart");
  Expect(bang != nullptr && bang->column == 9, "the text after the wide glyphs starts after both of their cells");
  Expect(model.header[frame::kCursorShown] == 1 && model.header[frame::kCursorRow] == 2 &&
             model.header[frame::kCursorColumn] == 2 && model.header[frame::kCursorColor] == static_cast<std::int32_t>(kCursor),
         [&] {
           return "the cursor sits after the prompt: row " + std::to_string(model.header[frame::kCursorRow]) + " column " +
                  std::to_string(model.header[frame::kCursorColumn]);
         });
  Expect(model.header[frame::kBackground] == static_cast<std::int32_t>(kBackground), "the base is the palette's background");
}

void TestAHiddenCursorStillSaysWhereTextIsTyped() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, "\x1b[?25lfirst\r\n> ");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.RowText(1).starts_with(">"); }),
         [&] { return "the prompt arrives, row 1 is [" + model.RowText(1) + "]"; });
  Expect(model.header[frame::kCursorShown] == 0, "the program hid its cursor");
  Expect(model.header[frame::kCursorRow] == 1 && model.header[frame::kCursorColumn] == 2 &&
             model.header[frame::kCursorColor] == static_cast<std::int32_t>(kCursor),
         [&] {
           return "text that is being composed is drawn at the prompt, not at row " +
                  std::to_string(model.header[frame::kCursorRow]) + " column " +
                  std::to_string(model.header[frame::kCursorColumn]);
         });
}

void TestAnIdleTerminalNeitherWakesNorRedraws() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, "ready\r\n");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  Expect(CursorReaches(terminal.get(), model, 1), "the line arrives whole");
  Settle(terminal.get(), model);
  Expect(!WokenWithin(terminal.get(), std::chrono::milliseconds(500)), "nothing wakes an idle terminal");
  Expect(mi_terminal_frame(terminal.get()) == 0, "and a frame asked for anyway reports no change");
}

void TestABellBurstIsOneBellUntilItGoesQuiet() {
  using std::chrono::milliseconds;
  const auto start = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);
  mobile::BellBurst burst;
  Expect(burst.Starts(start), "the first bell starts a burst");
  Expect(!burst.Starts(start + milliseconds(100)), "a bell soon after it is the same burst");
  Expect(!burst.Starts(start + milliseconds(300)),
         "and so is one less than the quiet time after the last bell, though more after the first");
  Expect(burst.Starts(start + milliseconds(300) + mobile::BellBurst::kQuiet), "a bell after the quiet time starts another");
}

void TestABellMarksOneFrameAndOnlyThatOne() {
  TemporaryDirectory dir;
  WriteFile(dir.path() / "session.rec", "ding\x07\x07\x07\r\n");
  const mobile::RecordedTerminalHost host(dir.path() / "session.rec", "/bin/sh", "exec cat", kPrefetchLines);
  WatchedScreen phone(kRows, kColumns);
  Expect(phone.screen.Open(host, {}), "the terminal opens");
  auto now = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);
  const auto cursor_reaches = [&](std::int32_t row) {
    return phone.Reaches([row](const Model& m) { return m.header[frame::kCursorRow] == row; }, [&] { return now; });
  };
  Expect(cursor_reaches(1), "the recording arrives");
  Expect(phone.model.bells == 1,
         [&] { return "three bells in one burst mark one frame, not " + std::to_string(phone.model.bells); });

  const auto type_a_bell = [&] {
    const std::int32_t row = phone.model.header[frame::kCursorRow];
    phone.screen.CommitText("\x07\n");
    Expect(cursor_reaches(row + 2), "cat prints the typed bell back");
  };
  now += mobile::BellBurst::kQuiet;
  type_a_bell();
  Expect(phone.model.bells == 2, "a bell after a quiet spell marks a frame again");
  now += mobile::BellBurst::kQuiet / 2;
  type_a_bell();
  Expect(phone.model.bells == 2, "a bell in a later frame, inside the quiet time, is the same burst");
}

void TestTypingDamagesOnlyTheRowItChanges() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, "one\r\ntwo\r\n");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  Expect(CursorReaches(terminal.get(), model, 2), "both lines arrive");
  mi_terminal_commit_text(terminal.get(), "x");
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.RowText(2) == "x"; }),
         [&] { return "the echo reaches row 2, which reads [" + model.RowText(2) + "]"; });
  Expect(model.last_damaged == 1, [&] { return "one row is damaged, not " + std::to_string(model.last_damaged); });
  Expect(model.header[frame::kCursorColumn] == 1, "the cursor moved past the echo");
}

void TestKeysAndPasteReachTheHost() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, "");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  mi_terminal_commit_text(terminal.get(), "abc");
  mi_terminal_key(terminal.get(), kKeycodeEnter, 0, 0, 0);
  Expect(PumpUntil(terminal.get(), model,
                   [](const Model& m) { return m.RowText(0) == "abc" && m.RowText(1) == "abc"; }),
         [&] { return "the typed line and cat's copy of it: [" + model.RowText(0) + "] [" + model.RowText(1) + "]"; });
  mi_terminal_paste(terminal.get(), "pasted");
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.RowText(2) == "pasted"; }),
         [&] { return "a paste arrives as text: [" + model.RowText(2) + "]"; });
}

void TestStickyModifiersAndRepeatReachTheHostAsTheEncoderBytes() {
  TemporaryDirectory dir;
  constexpr int kWide = 120;
  const Terminal terminal =
      OpenRecording(dir, "", kRows, kWide, "stty raw -echo; printf ready:; exec cat -v");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  AwaitTheProgram(terminal.get(), model);
  std::string expected(kProgramReady);
  const auto expect_sent = [&](std::string_view bytes, std::string_view what) {
    expected += bytes;
    Expect(PumpUntil(terminal.get(), model, [&](const Model& m) { return m.RowText(0) == expected; }),
           [&] { return std::string(what) + ": [" + model.RowText(0) + "] wanted [" + expected + "]"; });
  };
  const auto modifiers_shown = [&](int armed, int locked) {
    FrameInto(terminal.get(), model);
    return model.header[frame::kArmed] == armed && model.header[frame::kLocked] == locked;
  };
  const auto key = [&](int keycode) { mi_terminal_key(terminal.get(), keycode, 0, 0, 0); };
  constexpr int kCtrl = 1;
  constexpr int kAlt = 2;
  constexpr int kShift = 4;

  mi_terminal_tap_modifier(terminal.get(), kCtrl);
  Expect(modifiers_shown(kCtrl, 0), "one tap arms Ctrl");
  mi_terminal_commit_text(terminal.get(), "c");
  expect_sent("^C", "armed Ctrl then c from the soft keyboard sends 0x03");
  Expect(modifiers_shown(0, 0), "and the arm is spent");

  mi_terminal_tap_modifier(terminal.get(), kCtrl);
  mi_terminal_tap_modifier(terminal.get(), kCtrl);
  Expect(modifiers_shown(0, kCtrl), "a second tap locks Ctrl");
  mi_terminal_commit_text(terminal.get(), "a");
  key(kKeycodeDpadLeft);
  expect_sent("^A^[[1;5D", "locked Ctrl applies to every key: Ctrl+A, Ctrl+Left");
  Expect(modifiers_shown(0, kCtrl), "and stays locked");
  mi_terminal_tap_modifier(terminal.get(), kCtrl);
  Expect(modifiers_shown(0, 0), "a third tap releases it");

  mi_terminal_tap_modifier(terminal.get(), kShift);
  key(kKeycodeTab);
  expect_sent("^[[Z", "Shift+Tab");
  mi_terminal_tap_modifier(terminal.get(), kAlt);
  key(kKeycodeF4);
  expect_sent("^[[1;3S", "Alt+F4");
  mi_terminal_tap_modifier(terminal.get(), kShift);
  key(kKeycodePageUp);
  expect_sent("^[[5;2~", "Shift+PgUp");
  mi_terminal_tap_modifier(terminal.get(), kCtrl);
  mi_terminal_tap_modifier(terminal.get(), kShift);
  key(kKeycodeDpadUp);
  expect_sent("^[[1;6A", "armed Ctrl and Shift combine");
  mi_terminal_tap_modifier(terminal.get(), kShift);
  mi_terminal_commit_text(terminal.get(), "ab");
  expect_sent("Ab", "armed Shift capitalises the next letter only");

  mi_terminal_tap_modifier(terminal.get(), kCtrl);
  key(kKeycodeDpadRight);
  mi_terminal_repeat_key(terminal.get());
  mi_terminal_repeat_key(terminal.get());
  expect_sent("^[[1;5C^[[1;5C^[[1;5C", "a held key repeats with the modifiers it was pressed with");
  Expect(modifiers_shown(0, 0), "while the arm was spent by the first press");
  mi_terminal_commit_text(terminal.get(), "x");
  mi_terminal_repeat_key(terminal.get());
  expect_sent("x", "typed text ends the repeat");
}

void TestASoftKeyboardNewlineIsEnter() {
  TemporaryDirectory dir;
  const Terminal terminal =
      OpenRecording(dir, "", kRows, kColumns, "stty -icrnl -icanon -echo; echo ready:; exec cat");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  AwaitTheProgram(terminal.get(), model);
  mi_terminal_commit_text(terminal.get(), "one\ntwo\n");
  Expect(PumpUntil(terminal.get(), model,
                   [](const Model& m) { return m.RowText(1) == "two" && m.RowsEqualTo("one") == 0; }),
         [&] { return "each newline reaches the host as Enter's carriage return, so on a raw tty \"two\" overwrites "
                      "\"one\": [" + model.RowText(1) + "] [" + model.RowText(2) + "]"; });
}

void TestAPasteIsBracketedWholeWhenTheProgramAsks() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, "", kRows, 120,
                                          "stty raw -echo; printf '\\033[?2004hready:'; exec cat -v");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  AwaitTheProgram(terminal.get(), model);
  mi_terminal_paste(terminal.get(), "one\ntwo\n");
  Expect(PumpUntil(terminal.get(), model,
                   [](const Model& m) { return m.RowText(0) == "ready:^[[200~one^Mtwo^M^[[201~"; }),
         [&] { return "the whole paste arrives in one bracket, its newlines as carriage returns inside it: [" +
                      model.RowText(0) + "]"; });
}

void TestTextWithANulCharacterReachesTheHostWhole() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, "", kRows, 120, "stty raw -echo; printf ready:; exec cat -v");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  AwaitTheProgram(terminal.get(), model);
  const std::string with_nul("a\0b", 3);
  mi_terminal_commit_text(terminal.get(), with_nul);
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.RowText(0) == "ready:a^@b"; }),
         [&] { return "typed text is sent past its NUL character: [" + model.RowText(0) + "]"; });
  mi_terminal_paste(terminal.get(), with_nul);
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.RowText(0) == "ready:a^@ba^@b"; }),
         [&] { return "and so is pasted text: [" + model.RowText(0) + "]"; });
}

void TestScrollbackPagesOlderLinesFromTheHost() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, NumberedLines(1200));
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.AnyRowContains("line 1200"); }),
         "the last line arrives");
  mi_terminal_scroll(terminal.get(), 3);
  FrameInto(terminal.get(), model);
  Expect(model.RowText(0) == "line 1191", [&] { return "three rows back shows line 1191, not [" + model.RowText(0) + "]"; });
  const bool reached_top = PumpUntil(terminal.get(), model, [&](const Model& m) {
    mi_terminal_scroll(terminal.get(), 400);
    return m.RowText(0) == "line 1";
  }, std::chrono::seconds(10));
  Expect(reached_top, [&] { return "scrolling pages older lines in from the host down to line 1, at [" + model.RowText(0) + "]"; });
  mi_terminal_commit_text(terminal.get(), "z");
  FrameInto(terminal.get(), model);
  Expect(model.header[frame::kScrollBack] == 0, "typing returns to the tail");
}

void TestTextBeingComposedBringsTheScreenBackToTheOutput() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(dir, NumberedLines(100));
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.AnyRowContains("line 100"); }),
         "the last line arrives");
  mi_terminal_scroll(terminal.get(), 20);
  FrameInto(terminal.get(), model);
  Expect(model.header[frame::kScrollBack] == 20 && model.header[frame::kCursorShown] == 0,
         "older lines are read and the cursor is out of sight");
  mi_terminal_follow_output(terminal.get());
  FrameInto(terminal.get(), model);
  Expect(model.header[frame::kScrollBack] == 0 && model.header[frame::kCursorShown] == 1,
         "the screen is back where the composed text will be typed");
}

std::string NumberedLines(int first, int last) {
  std::string text;
  for (int line = first; line <= last; ++line) {
    text += "line " + std::to_string(line) + "\n";
  }
  return text;
}

bool WriteAll(int fd, std::string_view bytes) {
  while (!bytes.empty()) {
    const ssize_t wrote = ::write(fd, bytes.data(), bytes.size());
    if (wrote <= 0) {
      return false;
    }
    bytes.remove_prefix(static_cast<std::size_t>(wrote));
  }
  return true;
}

std::string SelectedText(MiTerminal* terminal) {
  char* text = mi_terminal_selection_text(terminal);
  std::string selected = text != nullptr ? text : "";
  mi_free(text);
  return selected;
}

void TestReadingScrollbackStaysOnItsLinesAsOutputArrives() {
  TemporaryDirectory dir;
  const std::filesystem::path fifo = dir.path() / "output";
  Expect(::mkfifo(fifo.c_str(), 0600) == 0, "the output fifo exists");
  const Terminal terminal = OpenRecording(dir, "", kRows, kColumns, "exec cat '" + fifo.string() + "'");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  const int output = ::open(fifo.c_str(), O_WRONLY | O_CLOEXEC);
  Expect(output >= 0, "the program's output is open");
  Model model;
  Expect(WriteAll(output, NumberedLines(1, 2400)), "the first lines are written");
  Expect(PumpUntil(terminal.get(), model,
                   [](const Model& m) { return m.RowText(kRows - 2) == "line 2400" && m.RowText(kRows - 1).empty(); }),
         "the first lines arrive");
  const std::int32_t lines_before = model.header[frame::kLineCount];
  mi_terminal_scroll(terminal.get(), 30);
  FrameInto(terminal.get(), model);
  const std::string top = model.RowText(0);
  Expect(top.rfind("line 23", 0) == 0, "thirty rows back reads the 2300s: [" + top + "]");
  Expect(mi_terminal_select_word(terminal.get(), 2, 5) == 1, "a number on screen is selected");
  const std::string selected = SelectedText(terminal.get());

  Expect(WriteAll(output, NumberedLines(2401, 2800)), "more lines are written");
  Expect(PumpUntil(terminal.get(), model, [](const Model& m) { return m.header[frame::kScrollBack] == 30 + 400; }),
         [&] { return "the view is now 400 lines further from the end, not at " +
                      std::to_string(model.header[frame::kScrollBack]); });
  Expect(model.header[frame::kLineCount] < lines_before, "the scrollback cap trimmed the oldest lines");
  Expect(model.RowText(0) == top, "the view stays on [" + top + "], not [" + model.RowText(0) + "]");
  Expect(SelectedText(terminal.get()) == selected,
         "the selection stays on its word [" + selected + "], not [" + SelectedText(terminal.get()) + "]");

  mi_terminal_commit_text(terminal.get(), "z");
  FrameInto(terminal.get(), model);
  Expect(model.header[frame::kScrollBack] == 0 && model.AnyRowContains("line 2800"), "typing returns to the end");
  ::close(output);
}

class DeafToResizes final : public terminal::TerminalHostChannel {
 public:
  explicit DeafToResizes(std::shared_ptr<terminal::TerminalHostChannel> host) : host_(std::move(host)) {}
  void Send(const terminal::TerminalInputEvent& event) override { host_->Send(event); }
  void Resize(std::size_t, std::size_t) override {}
  void Leave(terminal::HostLeave how) override { host_->Leave(how); }
  terminal::HostIdentity identity() const override { return host_->identity(); }

 private:
  std::shared_ptr<terminal::TerminalHostChannel> host_;
};

class HostThatNeverAnswersAResize final : public mobile::TerminalOnlyLauncher {
 public:
  explicit HostThatNeverAnswersAResize(const std::filesystem::path& recording)
      : host_(recording, "/bin/sh", "exec cat", kPrefetchLines) {}
  bool Ready() const override { return true; }
  std::string_view description() const override { return "deaf"; }
  std::shared_ptr<terminal::TerminalHostChannel> OpenTerminal(const OpenRequest& request,
                                                              terminal::TerminalSession& session,
                                                              std::string* error) const override {
    return std::make_shared<DeafToResizes>(host_.OpenTerminal(request, session, error));
  }

 private:
  mobile::RecordedTerminalHost host_;
};

void TestAViewThatGrowsWhileReadingHistoryIsFilled() {
  TemporaryDirectory dir;
  WriteFile(dir.path() / "session.rec", NumberedLines(200));
  const HostThatNeverAnswersAResize host(dir.path() / "session.rec");
  WatchedScreen phone(kRows, kColumns);
  Expect(phone.screen.Open(host, {}), "the terminal opens");
  phone.AwaitShown("line 200\n");
  phone.screen.Scroll(100);
  phone.Frame();
  const std::string top = phone.model.RowText(0);
  phone.screen.Resize(kRows * 2, kColumns);
  phone.Frame();
  Expect(phone.model.RowText(0) == top, "the view stays on [" + top + "], not [" + phone.model.RowText(0) + "]");
  for (int row = 0; row < kRows * 2; ++row) {
    Expect(phone.model.RowText(row).starts_with("line "), "row " + std::to_string(row) + " of the taller view is filled");
  }
}

void TestSelectionAndLinks() {
  TemporaryDirectory dir;
  const Terminal terminal = OpenRecording(
      dir, "copy /srv/app.log now\r\nsee https://example.com/a?b=1.\r\n\x1b]8;;https://osc.example/x\x1b\\here\x1b]8;;\x1b\\ and "
           "\x1b]8;;file:///etc/passwd\x1b\\there\x1b]8;;\x1b\\\r\n");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  PumpUntil(terminal.get(), model, [](const Model& m) { return m.AnyRowContains("there"); });
  Expect(mi_terminal_select_word(terminal.get(), 0, 8) == 1, "a long press selects the word under it");
  char* word = mi_terminal_selection_text(terminal.get());
  Expect(std::string(word) == "/srv/app.log", [&] { return std::string("the word is the whole path: [") + word + "]"; });
  mi_free(word);
  mi_terminal_extend_selection(terminal.get(), 0, 19);
  char* extended = mi_terminal_selection_text(terminal.get());
  Expect(std::string(extended) == "/srv/app.log now", [&] { return std::string("dragging extends by words: [") + extended + "]"; });
  mi_free(extended);
  FrameInto(terminal.get(), model);
  Expect(!model.rows[0].fills.empty(), "the selection is washed");
  Expect(model.header[frame::kSelecting] == 1, "the frame says a selection is up");
  mi_terminal_clear_selection(terminal.get());
  FrameInto(terminal.get(), model);
  Expect(model.header[frame::kSelecting] == 0, "and says when it is gone");
  const auto link_at = [&](int row, int column) {
    char* link = mi_terminal_link_at(terminal.get(), row, column);
    std::string text(link);
    mi_free(link);
    return text;
  };
  Expect(link_at(1, 10) == "https://example.com/a?b=1", "a plain URL opens without its trailing full stop");
  Expect(link_at(2, 1) == "https://osc.example/x", "an OSC 8 link opens its target");
  Expect(link_at(2, 10).empty(), "a file link of the host's does not open on the phone");
  Expect(link_at(0, 2).empty(), "plain text is no link");
}

#if MICROIDE_PERF_HARNESS_BUILD
void TestTheFramePathAllocatesNothing() {
  TemporaryDirectory dir;
  const Terminal terminal =
      OpenRecording(dir, NumberedLines(60) + "\x1b[31mred\x1b[0m \xe4\xbd\xa0 \x1b[4munder\x1b[0m https://example.com\r\n");
  if (terminal == nullptr) {
    Expect(false, "the recording opens");
    return;
  }
  Model model;
  Expect(PumpUntil(terminal.get(), model,
                   [](const Model& m) { return m.RowText(kRows - 2).starts_with("red") && m.RowText(kRows - 1).empty(); }),
         "the last line arrives");
  const auto cycle = [&] {
    mi_terminal_scroll(terminal.get(), 2);
    Expect(mi_terminal_frame(terminal.get()) == 1, "scrolling changes the frame");
    mi_terminal_scroll(terminal.get(), -2);
    Expect(mi_terminal_frame(terminal.get()) == 1, "and scrolling back does too");
    mi_terminal_select_word(terminal.get(), kRows - 2, 1);
    Expect(mi_terminal_frame(terminal.get()) == 1, "selecting changes the frame");
    mi_terminal_clear_selection(terminal.get());
    Expect(mi_terminal_frame(terminal.get()) == 1, "and clearing it does too");
    Expect(mi_terminal_frame(terminal.get()) == 0, "an unchanged frame reports nothing");
  };
  cycle();
  const perf::AllocationSnapshot before = perf::Allocations::Snapshot();
  for (int round = 0; round < 50; ++round) {
    cycle();
  }
  const perf::AllocationDelta delta = perf::Allocations::DeltaSince(before);
  Expect(delta.allocations == 0, [&] {
    return std::to_string(delta.allocations) + " allocations in 250 frames that scroll, select and repaint";
  });
}
#endif

}

void RegisterMobileTerminalTests(std::vector<TestCase>& tests) {
  AddTest(tests, "MobileTerminal/ARecordingRendersWithItsColoursWideGlyphsAndCursor",
          TestARecordingRendersWithItsColoursWideGlyphsAndCursor);
  AddTest(tests, "MobileTerminal/AnIdleTerminalNeitherWakesNorRedraws", TestAnIdleTerminalNeitherWakesNorRedraws);
  AddTest(tests, "MobileTerminal/AHiddenCursorStillSaysWhereTextIsTyped", TestAHiddenCursorStillSaysWhereTextIsTyped);
  AddTest(tests, "MobileTerminal/TextBeingComposedBringsTheScreenBackToTheOutput",
          TestTextBeingComposedBringsTheScreenBackToTheOutput);
  AddTest(tests, "MobileTerminal/TypingDamagesOnlyTheRowItChanges", TestTypingDamagesOnlyTheRowItChanges);
  AddTest(tests, "MobileTerminal/ABellBurstIsOneBellUntilItGoesQuiet", TestABellBurstIsOneBellUntilItGoesQuiet);
  AddTest(tests, "MobileTerminal/ABellMarksOneFrameAndOnlyThatOne", TestABellMarksOneFrameAndOnlyThatOne);
  AddTest(tests, "MobileTerminal/KeysAndPasteReachTheHost", TestKeysAndPasteReachTheHost);
  AddTest(tests, "MobileTerminal/ASoftKeyboardNewlineIsEnter", TestASoftKeyboardNewlineIsEnter);
  AddTest(tests, "MobileTerminal/StickyModifiersAndRepeatReachTheHostAsTheEncoderBytes",
          TestStickyModifiersAndRepeatReachTheHostAsTheEncoderBytes);
  AddTest(tests, "MobileTerminal/APasteIsBracketedWholeWhenTheProgramAsks", TestAPasteIsBracketedWholeWhenTheProgramAsks);
  AddTest(tests, "MobileTerminal/TextWithANulCharacterReachesTheHostWhole", TestTextWithANulCharacterReachesTheHostWhole);
  AddTest(tests, "MobileTerminal/ScrollbackPagesOlderLinesFromTheHost", TestScrollbackPagesOlderLinesFromTheHost);
  AddTest(tests, "MobileTerminal/ReadingScrollbackStaysOnItsLinesAsOutputArrives",
          TestReadingScrollbackStaysOnItsLinesAsOutputArrives);
  AddTest(tests, "MobileTerminal/AViewThatGrowsWhileReadingHistoryIsFilled",
          TestAViewThatGrowsWhileReadingHistoryIsFilled);
  AddTest(tests, "MobileTerminal/SelectionAndLinks", TestSelectionAndLinks);
#if MICROIDE_PERF_HARNESS_BUILD
  AddTest(tests, "MobileTerminal/TheFramePathAllocatesNothing", TestTheFramePathAllocatesNothing);
#endif
}

}
