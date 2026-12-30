#include "TestSupport.h"
#include "TerminalSessionTestAccess.h"
#include "support/TerminalHostMirror.h"

#include "platform/ProcessLauncher.h"
#include "terminal/TerminalHostFrameBuilder.h"
#include "terminal/TerminalHostWire.h"
#include "terminal/TerminalSession.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests {
namespace {

using terminal::DecodeTerminalHostFrame;
using terminal::DecodeTerminalInputEvents;
using terminal::EncodeTerminalHostFrame;
using terminal::EncodeTerminalInputEvent;
using terminal::TerminalHostFrame;
using terminal::TerminalHostFrameBuilder;
using terminal::TerminalHostRun;
using terminal::TerminalInputEvent;
using terminal::TerminalLine;
using terminal::TerminalSession;


void TestHostBellReachesTheClientOnce() {
  Mirror mirror(4, 20);
  mirror.Write("build done\x07");
  Expect(mirror.Sync(), "the frame applies");
  Expect(mirror.frame.has(TerminalHostFrame::kBell), "the frame after a BEL carries it");
  Expect(mirror.client.ConsumeBell(), "and the client rings");
  mirror.Write("more");
  Expect(mirror.Sync(), "the next frame applies");
  Expect(!mirror.frame.has(TerminalHostFrame::kBell), "the next frame does not repeat it");
  Expect(!mirror.client.ConsumeBell(), "so the client rang once");
}

void TestHostUnderlineColourReachesTheClient() {
  Mirror mirror(4, 40);
  TerminalSessionTestAccess::InternLink(mirror.client, "https://unrelated.example");
  mirror.Write("ok \x1b[4:3;58;2;250;20;30merr\x1b[0m done");
  Expect(mirror.Sync(), "the frame applies");
  Expect(mirror.frame.extras.size() == 1 && mirror.frame.extras[0].uri.empty() &&
             mirror.frame.extras[0].underline_color.has_value(),
         "the frame carries the one colour its lines use");
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  Expect(!lines.empty() && lines[0].cells.size() > 6, "the line arrived");
  if (lines.empty() || lines[0].cells.size() <= 6) {
    return;
  }
  const auto& cell = lines[0].cells[3];
  Expect(cell.style.underline() &&
             cell.style.underline_variant() == terminal::TerminalUnderlineVariant::Curly &&
             TerminalSessionTestAccess::UnderlineColorOf(mirror.client, cell.extra) ==
                 terminal::TerminalColor(util::Rgba8{250, 20, 30, 255}),
         "the client's cell is curly and resolves to the host's colour");
  Expect(mirror.client.LinkUri(cell.extra).empty(), "and is not a link");
  Expect(lines[0].cells[2].extra == 0 && lines[0].cells[7].extra == 0, "nor is anything around it");
}

void TestHostNotificationAndLinksReachTheClient() {
  Mirror mirror(4, 40);
  TerminalSessionTestAccess::InternLink(mirror.client, "https://unrelated.example");
  mirror.Write("\x1b]9;needs your input\x07");
  mirror.Write("see \x1b]8;;https://example.com/a\x1b\\docs\x1b]8;;\x1b\\ now");
  Expect(mirror.Sync(), "the frame applies");
  Expect(mirror.frame.notification.has_value() && mirror.frame.extras.size() == 1,
         "the frame carries the notification and the one link its lines use");
  const auto notification = mirror.client.ConsumeNotification();
  Expect(notification.has_value() && notification->body == "needs your input",
         "the client gets the notification");
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  Expect(!lines.empty() && lines[0].cells.size() > 8, "the line arrived");
  if (lines.empty() || lines[0].cells.size() <= 8) {
    return;
  }
  Expect(lines[0].cells[3].extra == 0 && lines[0].cells[8].extra == 0,
         "the cells outside the link carry none");
  Expect(mirror.client.LinkUri(lines[0].cells[4].extra) == "https://example.com/a" &&
             lines[0].cells[4].extra == lines[0].cells[7].extra,
         "every cell of the link text resolves to the host's URI");
  mirror.Write("x");
  Expect(mirror.Sync(), "the next frame applies");
  Expect(!mirror.frame.notification.has_value() && !mirror.client.ConsumeNotification(),
         "the notification is not repeated");
}

void TestHostFrameRoundTripsEveryField() {
  TerminalHostFrame frame;
  frame.rows = 3;
  frame.columns = 10;
  frame.flags = TerminalHostFrame::kMouseAny | TerminalHostFrame::kFocusEvents |
                TerminalHostFrame::kCursorVisible;
  frame.cursor_shape = terminal::TerminalCursorShape::Bar;
  frame.echo_ack = 77;
  frame.previous_top = 5;
  frame.screen_top = 9;
  frame.cursor_row = 2;
  frame.cursor_column = 9;
  frame.scrollback = {{TerminalHostRun::Kind::Promote, 1},
                      {TerminalHostRun::Kind::Lines, 2},
                      {TerminalHostRun::Kind::Gap, 1}};
  TerminalLine styled;
  for (const char* glyph : {"a", "\xc3\xa9", "\xe4\xb8\xad", "\x01"}) {
    terminal::TerminalCell cell;
    cell.SetUtf8(glyph);
    cell.style.foreground = util::Rgba8{1, 2, 3, 4};
    styled.cells.push_back(cell);
  }
  styled.cells[3].style.attrs = terminal::cell_attr::kBold;
  styled.wrapped_from_previous = true;
  frame.scrollback_lines = {styled, TerminalLine{}};
  frame.screen_keep = {true, false, true};
  frame.screen_lines = {styled};
  frame.title = "vim";
  frame.working_directory = "/home/u/project";
  frame.exit_code = 127;
  frame.clipboard = std::string("clip\0board", 10);
  frame.notification = terminal::TerminalHostNotification{.title = "agent", .body = "done"};
  frame.screen_lines[0].cells[1].extra = 7;
  frame.screen_lines[0].cells[2].extra = 9;
  frame.extras = {{.id = 7, .uri = "https://example.com/x"},
                  {.id = 9, .uri = "", .underline_color = util::Rgba8{200, 10, 20, 255}}};
  frame.edit = terminal::TerminalHostEdit{
      .token = 41, .path = "/srv/p/.git/COMMIT_EDITMSG", .line = 3, .text = std::string("msg\n\0tail", 9)};

  std::string wire;
  EncodeTerminalHostFrame(wire, frame);
  const std::optional<TerminalHostFrame> back = DecodeTerminalHostFrame(wire);
  Expect(back.has_value(), "the frame decodes");
  if (!back) {
    return;
  }
  Expect(back->rows == 3 && back->columns == 10 && back->flags == frame.flags &&
             back->cursor_shape == frame.cursor_shape && back->echo_ack == 77 &&
             back->previous_top == 5 && back->screen_top == 9 && back->cursor_row == 2 &&
             back->cursor_column == 9,
         "the header round-trips");
  Expect(back->scrollback.size() == 3 && back->scrollback[1].kind == TerminalHostRun::Kind::Lines &&
             back->scrollback[1].count == 2,
         "the runs round-trip");
  Expect(back->scrollback_lines.size() == 2 && terminal::SameLine(back->scrollback_lines[0], styled),
         "styled UTF-8 cells and the wrap flag round-trip");
  Expect(back->screen_keep == frame.screen_keep && back->screen_lines.size() == 1,
         "the keep bits round-trip");
  Expect(back->title == frame.title && back->working_directory == frame.working_directory &&
             back->exit_code == frame.exit_code && back->clipboard == frame.clipboard,
         "the outward signals round-trip");
  Expect(back->notification.has_value() && back->notification->title == "agent" &&
             back->notification->body == "done",
         "the notification round-trips");
  Expect(back->extras.size() == 2 && back->extras[0].id == 7 &&
             back->extras[0].uri == "https://example.com/x" &&
             !back->extras[0].underline_color.has_value() && back->extras[1].id == 9 &&
             back->extras[1].uri.empty() &&
             back->extras[1].underline_color == frame.extras[1].underline_color &&
             terminal::SameLine(back->screen_lines[0], frame.screen_lines[0]),
         "a cell's extra id and the extras (link, underline colour) round-trip");
  Expect(back->edit == frame.edit, "the file to edit round-trips, bytes and all");

  for (std::size_t length = 0; length < wire.size(); ++length) {
    Expect(!DecodeTerminalHostFrame(std::string_view(wire).substr(0, length)).has_value(),
           "a truncated frame is refused at " + std::to_string(length));
  }
  Expect(!DecodeTerminalHostFrame(wire + "x").has_value(), "trailing bytes are refused");
}

void TestHostFrameDecoderRefusesInconsistentFrames() {
  const auto encode = [](const TerminalHostFrame& frame) {
    std::string wire;
    EncodeTerminalHostFrame(wire, frame);
    return wire;
  };
  TerminalHostFrame base;
  base.screen_top = 4;
  base.previous_top = 2;
  base.scrollback = {{TerminalHostRun::Kind::Gap, 2}};
  Expect(DecodeTerminalHostFrame(encode(base)).has_value(), "the base frame is valid");

  TerminalHostFrame short_runs = base;
  short_runs.scrollback = {{TerminalHostRun::Kind::Gap, 1}};
  Expect(!DecodeTerminalHostFrame(encode(short_runs)).has_value(),
         "runs that do not cover the moved lines are refused");

  TerminalHostFrame dropped_first = base;
  dropped_first.scrollback = {{TerminalHostRun::Kind::Dropped, 1}, {TerminalHostRun::Kind::Gap, 1}};
  Expect(DecodeTerminalHostFrame(encode(dropped_first)).has_value(), "dropped lines lead the runs");

  TerminalHostFrame dropped_later = base;
  dropped_later.scrollback = {{TerminalHostRun::Kind::Gap, 1}, {TerminalHostRun::Kind::Dropped, 1}};
  Expect(!DecodeTerminalHostFrame(encode(dropped_later)).has_value(),
         "dropped lines after kept ones are refused");

  TerminalHostFrame missing_lines = base;
  missing_lines.scrollback = {{TerminalHostRun::Kind::Lines, 2}};
  Expect(!DecodeTerminalHostFrame(encode(missing_lines)).has_value(),
         "a Lines run without its lines is refused");

  TerminalHostFrame cursor_off_screen = base;
  cursor_off_screen.cursor_row = base.rows;
  Expect(!DecodeTerminalHostFrame(encode(cursor_off_screen)).has_value(),
         "a cursor outside the screen is refused");

  TerminalHostFrame too_many_rows = base;
  too_many_rows.rows = 2;
  too_many_rows.screen_keep = {false, false, false};
  too_many_rows.screen_lines = {TerminalLine{}, TerminalLine{}, TerminalLine{}};
  Expect(!DecodeTerminalHostFrame(encode(too_many_rows)).has_value(),
         "more screen lines than rows are refused");

  TerminalHostFrame promotes_past_a_screen = base;
  promotes_past_a_screen.previous_top = 0;
  promotes_past_a_screen.screen_top = 1'000'000'000'000;
  promotes_past_a_screen.scrollback = {{TerminalHostRun::Kind::Promote, 1'000'000'000'000}};
  Expect(!DecodeTerminalHostFrame(encode(promotes_past_a_screen)).has_value(),
         "promoted lines beyond one screen are refused");
  TerminalHostFrame promotes_a_screen = base;
  promotes_a_screen.previous_top = 0;
  promotes_a_screen.screen_top = terminal::kMaxHostTerminalDimension + 5;
  promotes_a_screen.scrollback = {{TerminalHostRun::Kind::Promote, terminal::kMaxHostTerminalDimension},
                                  {TerminalHostRun::Kind::Gap, 5}};
  Expect(DecodeTerminalHostFrame(encode(promotes_a_screen)).has_value(),
         "a whole screen of promoted lines (and a gap past it) decodes");

  TerminalHostFrame grew_with_runs = base;
  grew_with_runs.screen_top = 1;
  Expect(!DecodeTerminalHostFrame(encode(grew_with_runs)).has_value(),
         "a screen that grew upward carries no runs");
}

void TestAPaletteEntryCrossesTheWireAsAnEntry() {
  std::vector<TerminalLine> lines(1);
  lines[0].cells.resize(3);
  lines[0].cells[0].style.foreground = terminal::TerminalColor::Palette(9);
  lines[0].cells[1].style.background = terminal::TerminalColor::Palette(4);
  lines[0].cells[2].style.foreground = terminal::TerminalColor(util::Rgba8{0x01, 0x02, 0x03, 0xff});
  std::string page;
  terminal::EncodeTerminalLines(page, lines);
  const std::optional<std::vector<TerminalLine>> decoded = terminal::DecodeTerminalLines(page, 1);
  Expect(decoded.has_value() && decoded->size() == 1 && (*decoded)[0].cells.size() == 3,
         "the line decodes");
  if (!decoded.has_value() || decoded->empty() || (*decoded)[0].cells.size() != 3) {
    return;
  }
  const std::vector<terminal::TerminalCell>& cells = (*decoded)[0].cells;
  Expect(cells[0].style.foreground == terminal::TerminalColor::Palette(9) &&
             cells[1].style.background == terminal::TerminalColor::Palette(4),
         "a palette entry arrives as the entry, for the client's theme to colour");
  Expect(cells[2].style.foreground == terminal::TerminalColor(util::Rgba8{0x01, 0x02, 0x03, 0xff}),
         "a direct colour arrives as sent");

  terminal::TerminalColors colors;
  colors.foreground = util::Rgba8{0x12, 0x34, 0x56, 0xff};
  colors.ansi[15] = util::Rgba8{0xfe, 0xdc, 0xba, 0xff};
  const std::string text = terminal::EncodeTerminalColors(colors);
  Expect(terminal::DecodeTerminalColors(text) == std::optional<terminal::TerminalColors>(colors),
         "the theme's terminal colours round-trip: " + text);
  Expect(!terminal::DecodeTerminalColors(text.substr(1)).has_value() &&
             !terminal::DecodeTerminalColors(std::string(text.size(), 'g')).has_value(),
         "a short or malformed colour list is refused");
}

void TestHostDecodersBoundALineCountByWhatTheyExpect() {
  std::vector<TerminalLine> three(3);
  three[1].cells.resize(2);
  std::string page;
  terminal::EncodeTerminalLines(page, three);
  Expect(terminal::DecodeTerminalLines(page, 3).has_value(), "a page of the size asked for decodes");
  Expect(!terminal::DecodeTerminalLines(page, 2).has_value(),
         "a page with more lines than were asked for is refused");

  TerminalHostFrame frame;
  frame.rows = 4;
  frame.screen_keep = {true, false};
  frame.screen_lines = {TerminalLine{}, TerminalLine{}};
  std::string wire;
  EncodeTerminalHostFrame(wire, frame);
  Expect(!DecodeTerminalHostFrame(wire).has_value(),
         "more screen lines than the keep bits leave to send are refused");
  frame.screen_lines.resize(1);
  wire.clear();
  EncodeTerminalHostFrame(wire, frame);
  Expect(DecodeTerminalHostFrame(wire).has_value(), "and exactly that many decode");
}

void TestInputEventsRoundTrip() {
  std::vector<TerminalInputEvent> events;
  TerminalInputEvent key{.kind = TerminalInputEvent::Kind::Key, .seq = 1};
  key.key.key = terminal::TerminalKeyPress::Key::Char;
  key.key.codepoint = U'é';
  key.key.ctrl = true;
  events.push_back(key);
  events.push_back(TerminalInputEvent{.kind = TerminalInputEvent::Kind::Paste, .seq = 2,
                                      .text = "multi\nline"});
  events.push_back(TerminalInputEvent{.kind = TerminalInputEvent::Kind::MouseButton,
                                      .seq = 3,
                                      .button = terminal::TerminalMouseButton::Right,
                                      .pressed = true,
                                      .row = 4,
                                      .column = 70,
                                      .modifiers = util::kKeyModShift});
  events.push_back(TerminalInputEvent{.kind = TerminalInputEvent::Kind::Focus, .seq = 4,
                                      .pressed = false});
  std::string wire;
  for (const auto& event : events) {
    EncodeTerminalInputEvent(wire, event);
  }
  std::vector<TerminalInputEvent> back;
  Expect(DecodeTerminalInputEvents(wire, back) && back.size() == 4, "the batch decodes");
  if (back.size() != 4) {
    return;
  }
  Expect(back[0].key.codepoint == U'é' && back[0].key.ctrl && !back[0].key.alt,
         "a key keeps its codepoint and modifiers");
  Expect(back[1].text == "multi\nline" && back[1].seq == 2, "a paste keeps its text");
  Expect(back[2].button == terminal::TerminalMouseButton::Right && back[2].pressed &&
             back[2].row == 4 && back[2].column == 70 && back[2].modifiers == util::kKeyModShift,
         "a mouse event keeps its button, cell and modifiers");
  Expect(back[3].kind == TerminalInputEvent::Kind::Focus && !back[3].pressed, "focus out");
  std::vector<TerminalInputEvent> partial;
  Expect(!DecodeTerminalInputEvents(std::string_view(wire).substr(0, wire.size() - 1), partial),
         "a truncated batch is refused");
}

void TestClientMirrorsTheHostAsItScrolls() {
  Mirror mirror(5, 20);
  mirror.Write("$ ");
  Expect(mirror.Sync(), "the first frame applies");
  mirror.ExpectSame("a fresh prompt");

  for (int i = 0; i < 40; ++i) {
    mirror.Write("line " + std::to_string(i) + "\r\n");
    if (i % 7 == 0) {
      Expect(mirror.Sync(), "a frame mid-scroll applies");
      mirror.ExpectSame("mid-scroll at " + std::to_string(i));
    }
  }
  mirror.Write("$ ");
  Expect(mirror.Sync(), "the frame after the scroll applies");
  mirror.ExpectSame("after 40 lines of output");

  mirror.Write("l");
  Expect(mirror.Sync(), "the keystroke frame applies");
  Expect(mirror.frame.scrollback.empty() && mirror.frame.screen_lines.size() == 1,
         "an echoed keystroke ships one row, not the screen");
  mirror.ExpectSame("after a keystroke");

  mirror.host.CaptureForHost(mirror.builder.capture_from(),
                             mirror.builder.capture_lines_before_screen(500),
                             mirror.builder.program_status_generation(), mirror.capture);
  Expect(mirror.builder.UpToDate(mirror.capture), "an unchanged terminal is up to date");
}

void TestClientMirrorsClearsAndRewrites() {
  Mirror mirror(4, 12);
  mirror.Write("one\r\ntwo\r\nthree\r\nfour\r\nfive\r\n");
  Expect(mirror.Sync(), "sync");
  mirror.Write("\x1b[H\x1b[2J" "top\x1b[3;5Hmid");
  Expect(mirror.Sync(), "sync after a clear and a cursor move");
  mirror.ExpectSame("after clear + CUP");
  mirror.Write("\x1b[1;1H\x1b[2K" "rewritten");
  Expect(mirror.Sync(), "sync after an in-place rewrite");
  mirror.ExpectSame("after rewriting a row in place");
}

void ReattachFrom(Mirror& mirror, const std::optional<TerminalSession::HostResumePoint>& resume) {
  mirror.client.ReattachHost(mirror.channel);
  if (resume.has_value()) {
    mirror.builder.Resume(resume->screen_top, resume->alternate);
  } else {
    mirror.builder.Reset();
  }
}

void WriteNumberedLines(Mirror& mirror, int count) {
  for (int i = 0; i < count; ++i) {
    mirror.Write("line " + std::to_string(i) + "\r\n");
  }
}

void TestClientMirrorsALogAboveAPinnedRow() {
  Mirror mirror(6, 20);
  mirror.Write("\x1b[1;5r\x1b[6;1Hprogress\x1b[1;1H");
  Expect(mirror.Sync(), "the first frame applies");
  for (int i = 0; i < 40; ++i) {
    mirror.Write("package " + std::to_string(i) + "\r\n");
    if (i % 7 == 0) {
      Expect(mirror.Sync(), "a frame applies");
      mirror.ExpectSame("after package " + std::to_string(i));
    }
  }
  Expect(mirror.Sync(), "the last frame applies");
  mirror.ExpectSame("at the end");
  Expect(LineText(mirror.client.SnapshotLines().front()) == "package 0", "the whole log can be scrolled back to");
}

void TestClearingTheScrollbackClearsTheClientsToo() {
  Mirror mirror(4, 20);
  WriteNumberedLines(mirror, 30);
  mirror.Write("$ clear");
  Expect(mirror.Sync(), "the first frame applies");
  for (const char* since : {"", "after 1\r\nafter 2\r\nafter 3\r\nafter 4\r\nafter 5\r\n"}) {
    WriteNumberedLines(mirror, 30);
    Expect(mirror.Sync(), "more text is mirrored");
    mirror.Write(std::string("\x1b[H\x1b[2J\x1b[3J") + since);
    Expect(mirror.Sync(), "the cleared screen applies");
    mirror.ExpectSame("after a clear");
    Expect(mirror.client.LineCount() == mirror.host.LineCount(), "nothing older can be scrolled back to");
  }
  WriteNumberedLines(mirror, 30);
  Expect(mirror.Sync(), "text after the clear is mirrored");
  const std::size_t kept = mirror.client.LineCount();
  ReattachFrom(mirror, mirror.client.host_resume_point());
  Expect(mirror.Sync(), "the terminal is attached again");
  Expect(mirror.client.LineCount() == kept, "a clear already seen clears nothing again");
}

void TestClientMirrorsTheAlternateScreen() {
  Mirror mirror(4, 16);
  mirror.Write("shell 1\r\nshell 2\r\nshell 3\r\nshell 4\r\nshell 5\r\n$ vim");
  Expect(mirror.Sync(), "sync");
  mirror.Write("\x1b[?1049h\x1b[H\x1b[2Jvim screen\x1b[2;1H~");
  Expect(mirror.Sync(), "sync into the alternate screen");
  mirror.ExpectSame("on the alternate screen");
  mirror.Write("\x1b[3;1H~ more");
  Expect(mirror.Sync(), "sync on the alternate screen");
  mirror.ExpectSame("editing on the alternate screen");
  mirror.Write("\x1b[?1049l\r\n$ ");
  Expect(mirror.Sync(), "sync back to the primary screen");
  mirror.ExpectSame("back on the primary screen, scrollback intact");
}

void TestClientMirrorsReverseVideo() {
  Mirror mirror(4, 16);
  mirror.Write("$ ");
  Expect(mirror.Sync(), "sync");
  mirror.Write("\x1b[?5h");
  Expect(mirror.Sync(), "a reverse-video toggle alone ships a frame");
  Expect(mirror.client.screen_reverse_video(), "the client draws the screen reversed");
  mirror.Write("\x1b[?5l");
  Expect(mirror.Sync(), "and the toggle back ships one");
  Expect(!mirror.client.screen_reverse_video(), "the client draws it normally again");
}

void TestClientMirrorsThePointerShape() {
  Mirror mirror(4, 16);
  mirror.Write("$ ");
  Expect(mirror.Sync(), "sync");
  mirror.Write("\x1b]22;hand2\x07");
  Expect(mirror.Sync(), "a pointer change alone ships a frame");
  Expect(mirror.client.PointerShapeAt(0, 0) == terminal::TerminalPointerShape::Pointer,
         "the client shows the program's pointer");
  mirror.Write("\x1b]22;\x07");
  Expect(mirror.Sync(), "and its reset ships one");
  Expect(mirror.client.PointerShapeAt(0, 0) == terminal::TerminalPointerShape::None, "the panel decides again");
  terminal::TerminalHostFrame frame;
  frame.flags |= terminal::TerminalHostFrame::PointerShapeFlags(terminal::TerminalPointerShape::NeswResize);
  std::string bytes;
  terminal::EncodeTerminalHostFrame(bytes, frame);
  const auto decoded = terminal::DecodeTerminalHostFrame(bytes);
  Expect(decoded.has_value() && decoded->pointer_shape() == terminal::TerminalPointerShape::NeswResize &&
             decoded->has(terminal::TerminalHostFrame::kRunning),
         "the shape and the other flags share the field without touching each other");
}

void TestClientMirrorsAResize() {
  Mirror mirror(6, 20);
  for (int i = 0; i < 20; ++i) {
    mirror.Write("row " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(), "sync");
  mirror.host.Resize(3, 20);
  Expect(mirror.Sync(), "sync after a shrink");
  mirror.ExpectSame("after shrinking the host");
  mirror.host.Resize(9, 30);
  Expect(mirror.Sync(), "sync after a grow");
  mirror.ExpectSame("after growing the host back over its scrollback");
  mirror.Write("tail\r\n");
  Expect(mirror.Sync(), "sync after more output");
  mirror.ExpectSame("output after the resizes");
}

void TestCreditWindowWithholdsScrollbackAsOneCountedGap() {
  Mirror mirror(3, 20);
  Expect(mirror.Sync(), "sync");
  for (int i = 0; i < 30; ++i) {
    mirror.Write("flood " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(0), "a frame with no credit applies");
  std::uint64_t gap = 0;
  for (const auto& run : mirror.frame.scrollback) {
    Expect(run.kind != TerminalHostRun::Kind::Lines, "no scrollback line is sent without credit");
    gap += run.kind == TerminalHostRun::Kind::Gap ? run.count : 0;
  }
  Expect(gap > 0, "the withheld lines are counted");
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  bool saw_rule = false;
  for (const auto& line : lines) {
    saw_rule = saw_rule || LineText(line).find("lines not received yet") != std::string::npos;
  }
  Expect(saw_rule, "the gap is drawn as one counted rule");
  const std::vector<TerminalLine> host_lines = mirror.host.SnapshotLines();
  Expect(LineText(lines[lines.size() - 2]) == LineText(host_lines[host_lines.size() - 2]),
         "the visible screen arrives even with no credit");
}

void TestAGapRuleOnScreenFillsWithTheHostLinesItWithheld() {
  Mirror mirror(3, 20);
  mirror.host.SetMaxScrollbackLines(5000);
  mirror.client.SetMaxScrollbackLines(5000);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  mirror.Write("kept\r\n");
  Expect(mirror.Sync(), "the first line arrives in full");
  constexpr int kWithheld = 1200;
  for (int i = 0; i < kWithheld; ++i) {
    mirror.Write("flood " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(0), "a frame with no credit withholds the scrolled lines");
  std::uint64_t withheld = 0;
  for (const auto& run : mirror.frame.scrollback) {
    withheld += run.kind == TerminalHostRun::Kind::Gap ? run.count : 0;
  }
  Expect(withheld > 1000, "most of the flood is withheld behind the rule");
  Expect(mirror.Sync(), "and the next frame sends nothing older");
  const auto rule_row = [&]() -> std::optional<std::size_t> {
    const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (LineText(lines[i]).find("lines not received yet") != std::string::npos) {
        return i;
      }
    }
    return std::nullopt;
  };
  Expect(rule_row().has_value(), "the withheld lines are one rule");

  const std::uint64_t sequence = mirror.client.RowShiftSequence();
  std::size_t pages = 0;
  while (const std::optional<std::size_t> row = rule_row()) {
    if (++pages > 10) {
      break;
    }
    mirror.client.RequestHostGapFill(*row, 3);
  }
  Expect(!rule_row().has_value(), "the rule is gone once its lines are in");
  Expect(pages == 3 && mirror.channel->history_requests == 3,
         "1,200 withheld lines come in three pages of at most 500, got " + std::to_string(pages));
  mirror.ExpectSame("after the gap fills");

  std::vector<terminal::TerminalHostHistory::RowShift> shifts;
  Expect(mirror.client.RowShiftsSince(sequence, shifts) && shifts.size() == 3,
         "each page is a row shift");
  std::uint64_t added = 0;
  for (const auto& shift : shifts) {
    added += shift.added;
  }
  Expect(added == withheld - 1, "together they insert the withheld lines in place of the one rule: " +
                                   std::to_string(added) + " for " + std::to_string(withheld));

  mirror.client.RequestHostGapFill(0, mirror.client.SnapshotLines().size());
  Expect(mirror.channel->history_requests == 3, "with no rule on screen nothing is asked");
}

void TestABurstPastTheHostScrollbackInOneFrameLeavesNoRule() {
  Mirror mirror(3, 20);
  mirror.host.SetMaxScrollbackLines(200);
  mirror.client.SetMaxScrollbackLines(200);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  mirror.Write("kept\r\n");
  Expect(mirror.Sync(), "the first line arrives");
  for (int i = 0; i < 600; ++i) {
    mirror.Write("burst " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(), "the burst lands in one frame");
  for (const auto& line : mirror.client.SnapshotLines()) {
    Expect(LineText(line).find("\xe2\x8b\xaf") == std::string::npos,
           "lines past the scrollback limit draw no rule, got '" + LineText(line) + "'");
    Expect(LineText(line) != "kept", "and older lines go with them");
  }
  mirror.ExpectSame("the client holds what the host holds");
}

void TestAServerNotAskedToDropSendsTheLinesAsAGap() {
  Mirror mirror(3, 20);
  mirror.builder.set_drops_past_scrollback(false);
  mirror.host.SetMaxScrollbackLines(200);
  mirror.client.SetMaxScrollbackLines(200);
  Expect(mirror.Sync(), "sync");
  for (int i = 0; i < 600; ++i) {
    mirror.Write("burst " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(), "the burst lands in one frame");
  bool gap = false;
  for (const auto& run : mirror.frame.scrollback) {
    Expect(run.kind != TerminalHostRun::Kind::Dropped, "a client that did not ask gets no dropped run");
    gap = gap || run.kind == TerminalHostRun::Kind::Gap;
  }
  Expect(gap, "it gets the gap an older server sends");
}

void TestANewerClientShowsAnOlderServersOverflowAsLost() {
  Mirror mirror(3, 20);
  mirror.builder.set_drops_past_scrollback(false);
  mirror.host.SetMaxScrollbackLines(200);
  mirror.client.SetMaxScrollbackLines(5000);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  for (int i = 0; i < 600; ++i) {
    mirror.Write("burst " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(), "the burst lands in one frame, past the host's scrollback");
  const auto rule_says = [&](std::string_view words) {
    for (const auto& line : mirror.client.SnapshotLines()) {
      if (LineText(line).find(words) != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  Expect(rule_says("lines not received yet"), "the older server's gap is a rule the client offers to load");
  const std::size_t held = mirror.client.SnapshotLines().size();
  mirror.client.RequestHostGapFill(0, held);
  Expect(mirror.channel->history_requests == 1, "scrolled to, it asks the host once");
  Expect(rule_says("lines lost: output outran the connection") && !rule_says("not received yet"),
         "the host holds none of them, so the rule says they are lost");
  mirror.client.RequestHostGapFill(0, mirror.client.SnapshotLines().size());
  Expect(mirror.channel->history_requests == 1, "and never asks again");
}

void TestAGapFillsWhenTheClientScrollbackIsFull() {
  Mirror mirror(3, 20);
  mirror.host.SetMaxScrollbackLines(200);
  mirror.client.SetMaxScrollbackLines(200);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  for (int i = 0; i < 240; ++i) {
    mirror.Write("old " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(), "the scrollback fills");
  for (int i = 0; i < 20; ++i) {
    mirror.Write("new " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(0), "a frame with no credit withholds the new lines");
  const auto rule_row = [&]() -> std::optional<std::size_t> {
    const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
    for (std::size_t i = 0; i < lines.size(); ++i) {
      if (LineText(lines[i]).find("lines not received yet") != std::string::npos) {
        return i;
      }
    }
    return std::nullopt;
  };
  Expect(rule_row().has_value(), "the withheld lines are one rule that says they can still come");
  for (int pages = 0; pages < 4 && rule_row().has_value(); ++pages) {
    mirror.client.RequestHostGapFill(*rule_row(), 3);
  }
  Expect(!rule_row().has_value(), "scrolled into view, the rule loads its lines though the scrollback is full");
  const std::vector<TerminalLine> host_lines = mirror.host.SnapshotLines();
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  Expect(lines.size() <= 200 + 3 + (200 + 3) / 4, "and the scrollback stays within its limit");
  for (std::size_t i = 1; i <= 200 && i <= lines.size() && i <= host_lines.size(); ++i) {
    Expect(LineText(lines[lines.size() - i]) == LineText(host_lines[host_lines.size() - i]),
           "line " + std::to_string(i) + " from the bottom matches the host");
  }
}

void TestAnOutageOnTheAlternateScreenLeavesTheHistoryItsOwnLines() {
  Mirror mirror(3, 20);
  mirror.channel->history_source = &mirror.host;
  mirror.Write("before\r\n");
  Expect(mirror.Sync(), "sync");
  mirror.Write("\x1b[?1049hfull screen");
  Expect(mirror.Sync(), "a full-screen program starts");
  TerminalSessionTestAccess::SetDetachGrace(mirror.client, std::chrono::milliseconds(0));
  mirror.client.HostEnded(terminal::HostEnd::LinkLost, "no route");
  mirror.Write("!");
  Expect(mirror.Sync(), "the link returns under it");
  Expect(LineText(mirror.client.SnapshotLines().front()).find("was unreachable for") != std::string::npos,
         "the outage is told above the program's screen");
  mirror.Write("\x1b[?1049l");
  Expect(mirror.Sync(), "the program ends");
  mirror.ExpectSame("after the program");

  for (int i = 0; i < 30; ++i) {
    mirror.Write("flood " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(0), "the scrolled lines are withheld");
  mirror.client.RequestHostGapFill(0, mirror.client.SnapshotLines().size());
  Expect(mirror.channel->history_requests == 1, "the rule asks for them");
  mirror.ExpectSame("the lines fetched are the ones withheld");
}

void TestAGapTheHostNoLongerHoldsIsAskedForOnce() {
  Mirror mirror(3, 20);
  mirror.client.SetMaxScrollbackLines(5000);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  for (int i = 0; i < 40; ++i) {
    mirror.Write("flood " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(0), "the scrolled lines are withheld");
  for (int i = 0; i < 250; ++i) {
    mirror.Write("after " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(), "the lines after them arrive");
  mirror.host.SetMaxScrollbackLines(200);
  mirror.Write("more\r\n");
  Expect(mirror.Sync(), "the next frame applies");
  std::vector<TerminalLine> withheld;
  mirror.host.CaptureHostHistory(40, 40, withheld);
  Expect(withheld.empty(), "the host no longer holds the withheld lines");
  const std::size_t held = mirror.client.SnapshotLines().size();
  mirror.client.RequestHostGapFill(0, held);
  mirror.client.RequestHostGapFill(0, held);
  Expect(mirror.channel->history_requests == 1, "asked once, then known to be gone: " +
                                                     std::to_string(mirror.channel->history_requests));
  bool says_lost = false;
  for (const auto& line : mirror.client.SnapshotLines()) {
    says_lost = says_lost || LineText(line).find("lines lost: output outran the connection") != std::string::npos;
    Expect(LineText(line).find("not received yet") == std::string::npos,
           "a rule the host cannot fill does not promise its lines");
  }
  Expect(says_lost, "the rule says the lines are lost and why");
}

void TestAGrowingScreenTakesBackHostLinesFromAGapRule() {
  Mirror mirror(3, 20);
  Expect(mirror.Sync(), "sync");
  mirror.Write("kept\r\n");
  Expect(mirror.Sync(), "the first line arrives in full");
  for (int i = 0; i < 30; ++i) {
    mirror.Write("flood " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(0), "a frame with no credit withholds the scrolled lines");
  std::uint64_t withheld = 0;
  for (const auto& run : mirror.frame.scrollback) {
    withheld += run.kind == TerminalHostRun::Kind::Gap ? run.count : 0;
  }
  Expect(withheld > 4, "many lines are withheld behind one rule");

  mirror.host.Resize(7, 20);
  Expect(mirror.Sync(), "the taller frame applies");
  const std::vector<TerminalLine> host_lines = mirror.host.SnapshotLines();
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  Expect(lines.size() >= 8, "scrollback plus the taller screen");
  if (lines.size() < 8) {
    return;
  }
  const std::string rule = std::to_string(withheld - 4) + " lines not received yet";
  bool rule_found = false;
  bool kept_found = false;
  for (const auto& line : lines) {
    rule_found = rule_found || LineText(line).find(rule) != std::string::npos;
    kept_found = kept_found || LineText(line) == "kept";
  }
  Expect(rule_found, "the rule now stands for four fewer lines ('" + rule + "')");
  Expect(kept_found, "the real scrollback above the rule is untouched");
  for (std::size_t i = 1; i <= 7; ++i) {
    Expect(LineText(lines[lines.size() - i]) == LineText(host_lines[host_lines.size() - i]),
           "screen row " + std::to_string(7 - i) + " matches the host");
  }
  Expect(mirror.client.cursor_row() - (lines.size() - 7) ==
             mirror.host.cursor_row() - (host_lines.size() - 7),
         "and the cursor is on the same screen row");
}

void TestHostModeInputBecomesSemanticEvents() {
  Mirror mirror(4, 20);
  TerminalSession::KeyPress up;
  up.key = TerminalSession::KeyPress::Key::Up;
  Expect(mirror.client.SendKeyPress(up), "a key press is accepted");
  mirror.client.PasteText("pasted");
  mirror.client.SendBytes("raw");
  Expect(!mirror.client.SendMouseButton(TerminalSession::MouseButton::Left, true, 1, 1, 0) ||
             mirror.channel->events.size() == 3,
         "a click with no mouse tracking on the last frame is not forwarded");
  mirror.Write("\x1b[?1000h");
  Expect(mirror.Sync(), "sync the mouse mode");
  Expect(mirror.client.SendMouseButton(TerminalSession::MouseButton::Left, true, 1, 2, 0),
         "a click is forwarded once the program asked for the mouse");
  const auto& events = mirror.channel->events;
  Expect(events.size() == 4, "four events reached the channel, got " + std::to_string(events.size()));
  if (events.size() == 4) {
    Expect(events[0].kind == TerminalInputEvent::Kind::Key &&
               events[0].key.key == TerminalSession::KeyPress::Key::Up,
           "the key travels as a key, not as bytes encoded against stale modes");
    Expect(events[1].kind == TerminalInputEvent::Kind::Paste && events[1].text == "pasted",
           "a paste travels unbracketed; the host brackets it");
    Expect(events[2].kind == TerminalInputEvent::Kind::Bytes && events[2].text == "raw", "bytes");
    Expect(events[3].kind == TerminalInputEvent::Kind::MouseButton && events[3].column == 2,
           "the click");
    Expect(events[0].seq == 1 && events[1].seq == 2 && events[2].seq == 3 && events[3].seq == 4,
           "input_seq increases by one per event");
  }
  mirror.client.Resize(10, 40);
  Expect(mirror.channel->resized_rows == 10 && mirror.channel->resized_columns == 40,
         "a resize goes to the host");
  mirror.client.Stop();
  Expect(mirror.channel->left == terminal::HostLeave::EndIfLast, "stopping a host terminal closes its tab on the host");
}

void Type(TerminalSession& session, char32_t codepoint) {
  TerminalSession::KeyPress press;
  press.key = TerminalSession::KeyPress::Key::Char;
  press.codepoint = codepoint;
  (void)session.SendKeyPress(press);
}

std::string CursorLineText(const TerminalSession& session) {
  const std::vector<TerminalLine> lines = session.SnapshotLines();
  return session.cursor_row() < lines.size() ? LineText(lines[session.cursor_row()]) : "";
}

bool UnderlinedAt(const TerminalSession& session, std::size_t column) {
  const std::vector<TerminalLine> lines = session.SnapshotLines();
  if (session.cursor_row() >= lines.size() || column >= lines[session.cursor_row()].cells.size()) {
    return false;
  }
  return lines[session.cursor_row()].cells[column].style.underline();
}

void TestPredictionIsDrawnThenConfirmed() {
  Mirror mirror(4, 20);
  mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
  mirror.Write("$ ");
  Expect(mirror.Sync(), "sync");
  Type(mirror.client, U'a');
  Type(mirror.client, U'b');
  Expect(CursorLineText(mirror.client) == "$ ab", "both glyphs are drawn in the keystroke's frame");
  Expect(UnderlinedAt(mirror.client, 2) && UnderlinedAt(mirror.client, 3), "underlined while pending");
  Expect(mirror.client.cursor_column() == 4, "the cursor moves with the prediction");
  mirror.Write("a");
  Expect(mirror.Sync(1u << 30, 1), "the first echo arrives");
  Expect(CursorLineText(mirror.client) == "$ ab", "the second is still drawn after the first is confirmed");
  Expect(!UnderlinedAt(mirror.client, 2) && UnderlinedAt(mirror.client, 3),
         "the confirmed glyph is the host's, the pending one still underlined");
  mirror.Write("b");
  Expect(mirror.Sync(1u << 30, 2), "the second echo arrives");
  mirror.ExpectSame("after both echoes, the screen is exactly the host's");
  Expect(mirror.client.PendingPredictions() == 0, "nothing is pending");
}

void TestAnEchoFasterThanTheKeystrokeIsNotDrawnTwice() {
  Mirror mirror(4, 20);
  mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
  mirror.Write("$ ");
  Expect(mirror.Sync(), "sync");
  mirror.channel->on_send = [&mirror](const TerminalInputEvent& event) {
    mirror.Write("a");
    Expect(mirror.Sync(1u << 30, event.seq), "the echo arrives while the key is being sent");
  };
  Type(mirror.client, U'a');
  mirror.ExpectSame("the echoed key is on the screen once");
  Expect(mirror.client.PendingPredictions() == 0, "and nothing waits for an echo that came");
}

void TestOlderLinesArrivingUnderAPredictionLeaveEveryRowItsOwn() {
  Mirror mirror(3, 20);
  mirror.host.SetMaxScrollbackLines(5000);
  mirror.client.SetMaxScrollbackLines(5000);
  mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
  for (int i = 0; i < 900; ++i) {
    mirror.Write("line " + std::to_string(i) + "\r\n");
  }
  mirror.Write("$ ");
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  Type(mirror.client, U'a');
  Expect(CursorLineText(mirror.client) == "$ a", "the key is drawn");
  mirror.client.RequestOlderHostHistory();
  Expect(mirror.channel->history_requests == 1, "older lines were asked for");
  Expect(CursorLineText(mirror.client) == "$ a", "and it is still drawn above them");
  mirror.Write("b");
  Expect(mirror.Sync(1u << 30, 1), "the host answers with another letter");
  mirror.ExpectSame("the prediction is taken back from the row it was drawn on");
}

void TestALinkLostWhileOlderLinesLoadIsNotTheEndOfThem() {
  Mirror mirror(3, 20);
  mirror.host.SetMaxScrollbackLines(5000);
  mirror.client.SetMaxScrollbackLines(5000);
  const auto write_lines = [&mirror](int count) {
    for (int i = 0; i < count; ++i) {
      mirror.Write("line " + std::to_string(i) + "\r\n");
    }
  };
  write_lines(900);
  mirror.channel->history_source = &mirror.host;
  Expect(mirror.Sync(), "sync");
  write_lines(400);
  Expect(mirror.Sync(0), "the lines that scrolled off are withheld");
  const auto fetch = [&mirror] {
    mirror.client.RequestOlderHostHistory();
    mirror.client.RequestHostGapFill(0, mirror.client.SnapshotLines().size());
  };
  mirror.channel->history_link_lost = true;
  fetch();
  Expect(mirror.channel->history_requests == 2, "the older lines and the gap were asked for");
  mirror.channel->history_link_lost = false;
  fetch();
  Expect(mirror.channel->history_requests == 4, "and are asked for again once the link is back");
  mirror.ExpectSame("everything is there");
}

void TestLinksOfTheHiddenScreenOutliveManyNewOnes() {
  constexpr std::size_t kColumns = 200;
  Mirror mirror(50, kColumns);
  const auto link = [&mirror](const std::string& uri) { mirror.Write("\x1b]8;;" + uri + "\x1b\\x"); };
  link("https://main");
  mirror.Write("\x1b]8;;\x1b\\" + std::string(60, '\n'));
  Expect(mirror.Sync(), "sync");
  mirror.Write("\x1b[?1049h");
  for (std::size_t i = 0; i <= terminal::TerminalCellExtraTable::kMaxEntries; ++i) {
    if (i % (40 * kColumns) == 0) {
      Expect(mirror.Sync(), "sync");
      mirror.Write("\x1b[H");
    }
    link("https://" + std::to_string(i));
  }
  Expect(mirror.Sync(), "sync");
  mirror.Write("\x1b[?1049l");
  Expect(mirror.Sync(), "sync");
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  Expect(!lines.empty() && !lines.front().cells.empty(), "the first line is back");
  Expect(mirror.client.LinkUri(lines.front().cells.front().extra) == "https://main", "with its link");
}

void TestContradictedPredictionIsGoneAndSuppressesTheNext() {
  Mirror mirror(4, 20);
  mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
  mirror.Write("Password: ");
  Expect(mirror.Sync(), "sync");
  Type(mirror.client, U's');
  Expect(CursorLineText(mirror.client) == "Password: s", "drawn before the host answers");
  Expect(mirror.Sync(1u << 30, 1), "the frame covering it arrives, unchanged");
  mirror.ExpectSame("the contradicted glyph is gone within the round trip");
  Type(mirror.client, U'e');
  mirror.ExpectSame("after a contradiction nothing is drawn");
  mirror.Write("\r\n$ x");
  Expect(mirror.Sync(1u << 30, 2), "a frame covering the undrawn 'e'");
  mirror.ExpectSame("still nothing drawn: 'e' was never echoed");
  Type(mirror.client, U'y');
  mirror.ExpectSame("'y' is tracked but not drawn");
  mirror.Write("y");
  Expect(mirror.Sync(1u << 30, 3), "'y' echoes where it was predicted");
  Type(mirror.client, U'z');
  Expect(CursorLineText(mirror.client) == "$ xyz", "a confirmed prediction lifts the suppression");
}

void TestNothingIsPredictedWhereThePositionIsUnknown() {
  {
    Mirror mirror(3, 6);
    mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
    mirror.Write("abcde");
    Expect(mirror.Sync(), "sync");
    Type(mirror.client, U'f');
    mirror.ExpectSame("nothing at the right margin");
  }
  {
    Mirror mirror(3, 20);
    mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
    mirror.Write("$ \x1b[?25l");
    Expect(mirror.Sync(), "sync");
    Type(mirror.client, U'a');
    mirror.ExpectSame("nothing while the cursor is hidden");
  }
  {
    Mirror mirror(3, 20);
    mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
    mirror.Write("\x1b[?1049h~");
    Expect(mirror.Sync(), "sync");
    Type(mirror.client, U'a');
    mirror.ExpectSame("nothing on the alternate screen");
  }
  {
    Mirror mirror(3, 20);
    mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
    mirror.Write("$ ");
    Expect(mirror.Sync(), "sync");
    TerminalSession::KeyPress enter;
    enter.key = TerminalSession::KeyPress::Key::Enter;
    (void)mirror.client.SendKeyPress(enter);
    Type(mirror.client, U'a');
    mirror.ExpectSame("nothing after a control key until the host has answered it");
    mirror.Write("\r\n$ ");
    Expect(mirror.Sync(1u << 30, 1), "the host answers the Enter");
    Type(mirror.client, U'b');
    Expect(CursorLineText(mirror.client) == "$ b", "predicting resumes once it has");
  }
  {
    Mirror mirror(3, 20);
    mirror.Write("$ ");
    Expect(mirror.Sync(), "sync");
    Type(mirror.client, U'a');
    mirror.ExpectSame("adaptive draws nothing without a slow round trip");
  }
}


constexpr std::string_view kOutageStart = "[the host was unreachable for ";
constexpr std::string_view kOutageEnd = ": it stopped answering; what you typed meanwhile was not sent]";

std::string TextOf(const TerminalSession& session) {
  std::string text;
  for (const TerminalLine& line : session.SnapshotLines()) {
    text += LineText(line) + "\n";
  }
  return text;
}

bool ShowsTheOutageOnce(const TerminalSession& session) {
  const std::string text = TextOf(session);
  const std::size_t start = text.find(kOutageStart);
  const std::size_t end = text.find(kOutageEnd);
  return start != std::string::npos && start == text.rfind(kOutageStart) && end != std::string::npos && start < end &&
         text.find('\n', start) > end;
}

void LoseTheLinkPastTheGraceAndType(Mirror& mirror) {
  TerminalSessionTestAccess::SetDetachGrace(mirror.client, std::chrono::milliseconds(0));
  mirror.client.HostEnded(terminal::HostEnd::LinkLost, "it stopped answering", std::chrono::steady_clock::now());
  mirror.client.PasteText("typed");
}

void TestAnOutageLineOutlivesTheWholeScreenSentToAViewThatHadNone() {
  Mirror mirror(4, 100);
  WriteNumberedLines(mirror, 2);
  LoseTheLinkPastTheGraceAndType(mirror);
  const auto resume = mirror.client.host_resume_point();
  Expect(!resume.has_value(), "a view that never got a frame has no point to resume from");
  ReattachFrom(mirror, resume);
  Expect(mirror.Sync() && mirror.frame.has(TerminalHostFrame::kReset), "so the host sends the whole screen");
  Expect(ShowsTheOutageOnce(mirror.client), "and the outage's line is there after it:\n" + TextOf(mirror.client));
  Expect(TextOf(mirror.client).find("line 1\n") != std::string::npos, "with the host's lines");
}

void TestAnOutageLineOutlivesAScreenThatGrewMeanwhile() {
  Mirror mirror(4, 100);
  WriteNumberedLines(mirror, 12);
  Expect(mirror.Sync(), "sync");
  LoseTheLinkPastTheGraceAndType(mirror);
  const auto resume = mirror.client.host_resume_point();
  mirror.client.Resize(8, 100);
  mirror.host.Resize(8, 100);
  ReattachFrom(mirror, resume);
  Expect(mirror.Sync() && resume.has_value() && mirror.frame.screen_top < resume->screen_top,
         "the taller screen starts above the point the view resumes from");
  Expect(ShowsTheOutageOnce(mirror.client), "and the outage's line is there after it:\n" + TextOf(mirror.client));
  mirror.Write("after\r\n");
  Expect(mirror.Sync(), "the next frame fits");
  Expect(ShowsTheOutageOnce(mirror.client) && TextOf(mirror.client).find("after\n") != std::string::npos,
         "and leaves the line where it is:\n" + TextOf(mirror.client));
}

void TestAScreenThatGrowsLaterLeavesTheOutageLineAboveIt() {
  Mirror mirror(4, 100);
  WriteNumberedLines(mirror, 12);
  Expect(mirror.Sync(), "sync");
  LoseTheLinkPastTheGraceAndType(mirror);
  ReattachFrom(mirror, mirror.client.host_resume_point());
  Expect(mirror.Sync() && ShowsTheOutageOnce(mirror.client), "the line is written on return");
  mirror.client.Resize(8, 100);
  mirror.host.Resize(8, 100);
  Expect(mirror.Sync(), "the taller screen takes rows back from the scrollback");
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  Expect(ShowsTheOutageOnce(mirror.client) && lines.size() > 8 &&
             LineText(lines[lines.size() - 9]).starts_with(kOutageStart),
         "and the line is the row above it:\n" + TextOf(mirror.client));
  Expect(lines.size() > 8 && LineText(lines[lines.size() - 8]) == "line 5", "over the host's own rows");
}

void TestAnOutageLineOutlivesAFrameThatDoesNotFit() {
  Mirror mirror(4, 100);
  WriteNumberedLines(mirror, 12);
  Expect(mirror.Sync(), "sync");
  LoseTheLinkPastTheGraceAndType(mirror);
  mirror.client.ReattachHost(mirror.channel);
  mirror.builder.Resume(0, false);
  Expect(!mirror.Sync(), "a frame that continues another screen does not fit");
  mirror.builder.Reset();
  Expect(mirror.Sync(), "the whole screen asked for instead does");
  Expect(ShowsTheOutageOnce(mirror.client), "and the outage's line is there after it:\n" + TextOf(mirror.client));
}

void TestALinkLostAgainBeforeAnyFrameIsOneOutage() {
  Mirror mirror(4, 100);
  WriteNumberedLines(mirror, 2);
  Expect(mirror.Sync(), "sync");
  LoseTheLinkPastTheGraceAndType(mirror);
  const auto resume = mirror.client.host_resume_point();
  mirror.client.ReattachHost(mirror.channel);
  mirror.client.HostEnded(terminal::HostEnd::LinkLost, "the connection closed", std::chrono::steady_clock::now());
  Expect(mirror.client.host_status().detached, "the view is still without its host");
  Expect(TextOf(mirror.client).find("unreachable") == std::string::npos, "and nothing is written before the host answers");
  ReattachFrom(mirror, resume);
  Expect(mirror.Sync(), "the host's frame arrives");
  Expect(ShowsTheOutageOnce(mirror.client), "one line for the whole time, with what was typed in it:\n" + TextOf(mirror.client));
}

constexpr std::string_view kClosedOutage = ": the connection closed]";

void LoseTheLinkAndReturn(Mirror& mirror, std::string_view reason) {
  TerminalSessionTestAccess::SetDetachGrace(mirror.client, std::chrono::milliseconds(0));
  mirror.client.HostEnded(terminal::HostEnd::LinkLost, reason, std::chrono::steady_clock::now());
  ReattachFrom(mirror, mirror.client.host_resume_point());
}

std::optional<std::size_t> RowEndingWith(const std::vector<TerminalLine>& lines, std::string_view end) {
  for (std::size_t row = 0; row < lines.size(); ++row) {
    if (LineText(lines[row]).ends_with(end)) {
      return row;
    }
  }
  return std::nullopt;
}

void TestAWholeScreenSentLaterKeepsWhatTheClientWrote() {
  Mirror mirror(4, 100);
  WriteNumberedLines(mirror, 12);
  Expect(mirror.Sync(), "sync");
  LoseTheLinkAndReturn(mirror, "it stopped answering");
  Expect(mirror.Sync(), "the first outage ends");
  mirror.Write("between\r\n");
  Expect(mirror.Sync(), "the host goes on");
  LoseTheLinkAndReturn(mirror, "the connection closed");
  Expect(mirror.Sync(), "the second outage ends");
  mirror.Write("after\r\n");
  Expect(mirror.Sync(), "the host goes on again");

  mirror.builder.Reset();
  Expect(mirror.Sync() && mirror.frame.has(TerminalHostFrame::kReset), "the host sends its whole screen again");
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  const std::optional<std::size_t> first = RowEndingWith(lines, ": it stopped answering]");
  const std::optional<std::size_t> second = RowEndingWith(lines, kClosedOutage);
  Expect(first.has_value() && second.has_value() && *first + 1 == *second,
         "both outages are still told, in their order:\n" + TextOf(mirror.client));
  Expect(second.has_value() && lines.size() == *second + 1 + mirror.host.SnapshotLines().size() - mirror.frame.previous_top,
         "directly above the rows the host sent:\n" + TextOf(mirror.client));
  Expect(LineText(lines[lines.size() - 2]) == "after", "over the host's screen");

  mirror.Write("later\r\n");
  Expect(mirror.Sync(), "the next frame fits the rows that were kept");
  Expect(TextOf(mirror.client).find("after\nlater\n") != std::string::npos &&
             RowEndingWith(mirror.client.SnapshotLines(), kClosedOutage) == second,
         "and leaves them where they are:\n" + TextOf(mirror.client));
}

void TestAWholeScreenSentLaterSaysAgainWhichLinesAreNotReceived() {
  Mirror mirror(3, 20);
  const auto rules = [&mirror] {
    std::size_t count = 0;
    for (const TerminalLine& line : mirror.client.SnapshotLines()) {
      count += LineText(line).find("lines not received yet") != std::string::npos ? 1 : 0;
    }
    return count;
  };
  Expect(mirror.Sync(), "sync");
  mirror.Write("kept\r\n");
  Expect(mirror.Sync(), "the first line arrives in full");
  for (int i = 0; i < 30; ++i) {
    mirror.Write("flood " + std::to_string(i) + "\r\n");
  }
  Expect(mirror.Sync(0), "a frame with no credit withholds the scrolled lines");
  Expect(rules() == 1, "a rule stands for the lines not received:\n" + TextOf(mirror.client));

  mirror.builder.Reset();
  Expect(mirror.Sync(0) && mirror.frame.has(TerminalHostFrame::kReset),
         "the host sends its whole screen again, still with no credit for the lines above it");
  Expect(rules() == 1, "the one rule is the one this frame sent, the old one went with its rows:\n" +
                           TextOf(mirror.client));

  mirror.builder.Reset();
  Expect(mirror.Sync() && mirror.frame.has(TerminalHostFrame::kReset), "and again, with credit");
  Expect(rules() == 0, "no rule is left: the frame carried the lines themselves:\n" + TextOf(mirror.client));
  mirror.ExpectSame("every line the rule stood for is there");
  mirror.channel->history_source = &mirror.host;
  mirror.client.RequestHostGapFill(0, mirror.client.SnapshotLines().size());
  Expect(mirror.channel->history_requests == 0,
         "and no row asks the host for the lines of a rule that is gone, asked " +
             std::to_string(mirror.channel->history_requests));
}

void TestAWholeScreenSentToAFullScreenProgramKeepsWhatTheClientWrote() {
  Mirror mirror(4, 100);
  WriteNumberedLines(mirror, 12);
  Expect(mirror.Sync(), "sync");
  LoseTheLinkAndReturn(mirror, "the connection closed");
  Expect(mirror.Sync(), "the outage ends");
  mirror.Write("\x1b[?1049hfull screen");
  Expect(mirror.Sync(), "a full-screen program starts");
  mirror.builder.Reset();
  Expect(mirror.Sync() && mirror.frame.has(TerminalHostFrame::kReset), "the host sends its whole screen again");
  mirror.Write("\x1b[?1049l");
  Expect(mirror.Sync(), "the program ends");
  const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
  const std::optional<std::size_t> outage = RowEndingWith(lines, kClosedOutage);
  Expect(outage.has_value() && lines.size() > 4 && *outage < lines.size() - 4,
         "the outage is still told above the screen the program left:\n" + TextOf(mirror.client));
}

void TestTheEndOfAShellIsToldAfterItsLastOutput() {
  for (const bool full : {false, true}) {
    Mirror mirror(6, 100);
    WriteNumberedLines(mirror, full ? 12 : 2);
    Expect(mirror.Sync(), "sync");
    const std::vector<TerminalLine> before = mirror.client.SnapshotLines();
    std::size_t output = before.size();
    while (output > 0 && LineText(before[output - 1]).empty()) {
      --output;
    }
    mirror.client.HostEnded(terminal::HostEnd::LinkLost, "the connection closed", std::chrono::steady_clock::now());
    mirror.client.HostEnded(terminal::HostEnd::TerminalGone, "the server restarted");
    const std::vector<TerminalLine> lines = mirror.client.SnapshotLines();
    const std::optional<std::size_t> told = RowEndingWith(lines, "the shell ended; Enter starts a new one]");
    Expect(told == std::optional(output), "the line comes right after the last output:\n" + TextOf(mirror.client));
    Expect(told == std::optional(lines.size() - 1), "and nothing after it:\n" + TextOf(mirror.client));
    Expect(mirror.client.cursor_row() < lines.size(), "the cursor is on a line there is");
  }
}

class HostThatAnswersBeforeItReturns final : public platform::ProcessLauncher, public terminal::HostTerminalSource {
 public:
  std::vector<std::string> ResolveArgv(std::vector<std::string> argv) const override { return argv; }
  std::filesystem::path ResolveWorkingDirectory(std::filesystem::path cwd) const override { return cwd; }
  std::filesystem::path LocalPathFromHost(std::filesystem::path host_path) const override { return host_path; }
  platform::SubprocessResult Run(std::vector<std::string>, platform::SubprocessOptions) const override { return {}; }
  bool is_local() const override { return false; }
  std::string_view description() const override { return "a host that answers at once"; }
  bool Ready() const override { return true; }
  std::shared_ptr<terminal::TerminalHostChannel> OpenTerminal(const OpenRequest&, terminal::TerminalSession& session,
                                                              std::string*) const override {
    auto channel = std::make_shared<RecordingChannel>();
    session.ReattachHost(channel);
    session.HostEnded(terminal::HostEnd::OpenFailed, "no such shell");
    return channel;
  }
};

void TestATerminalTheHostRefusedAtOnceIsNotRunning() {
  terminal::TerminalSession session;
  Expect(session.StartArgv(HostThatAnswersBeforeItReturns(), "/work", {}, {"sh"}), "the request is sent");
  Expect(!session.running(), "the host's refusal is not overwritten by the end of the start");
  Expect(session.host_status().link_down, "and the terminal says it has no shell");
  session.Stop();
}

void TestModeChangeDuringABurstLeavesTheConfirmedScreenExact() {
  Mirror mirror(4, 20);
  mirror.client.SetPredictionMode(terminal::TerminalPredictionOverlay::Mode::Always);
  mirror.Write("$ ");
  Expect(mirror.Sync(), "sync");
  Type(mirror.client, U'v');
  Type(mirror.client, U'i');
  mirror.Write("v\x1b[?1049h\x1b[H\x1b[2J~\r\n~");
  Expect(mirror.Sync(1u << 30, 2), "the frame that switched screens");
  mirror.ExpectSame("the alternate screen exactly as the host has it");
  mirror.Write("\x1b[?1049l");
  Expect(mirror.Sync(1u << 30, 2), "back to the primary screen");
  mirror.ExpectSame("the primary screen exactly as the host has it");
}

}

void RegisterTerminalHostTests(std::vector<TestCase>& tests) {
  AddTest(tests, "TerminalHost/AnEchoFasterThanTheKeystrokeIsNotDrawnTwice",
          TestAnEchoFasterThanTheKeystrokeIsNotDrawnTwice);
  AddTest(tests, "TerminalHost/OlderLinesArrivingUnderAPredictionLeaveEveryRowItsOwn",
          TestOlderLinesArrivingUnderAPredictionLeaveEveryRowItsOwn);
  AddTest(tests, "TerminalHost/ALinkLostWhileOlderLinesLoadIsNotTheEndOfThem",
          TestALinkLostWhileOlderLinesLoadIsNotTheEndOfThem);
  AddTest(tests, "TerminalHost/LinksOfTheHiddenScreenOutliveManyNewOnes",
          TestLinksOfTheHiddenScreenOutliveManyNewOnes);
  AddTest(tests, "TerminalHost/FrameRoundTripsEveryField", TestHostFrameRoundTripsEveryField);
  AddTest(tests, "TerminalHost/ABurstPastTheHostScrollbackInOneFrameLeavesNoRule",
          TestABurstPastTheHostScrollbackInOneFrameLeavesNoRule);
  AddTest(tests, "TerminalHost/AServerNotAskedToDropSendsTheLinesAsAGap",
          TestAServerNotAskedToDropSendsTheLinesAsAGap);
  AddTest(tests, "TerminalHost/ANewerClientShowsAnOlderServersOverflowAsLost",
          TestANewerClientShowsAnOlderServersOverflowAsLost);
  AddTest(tests, "TerminalHost/AGapFillsWhenTheClientScrollbackIsFull",
          TestAGapFillsWhenTheClientScrollbackIsFull);
  AddTest(tests, "TerminalHost/DecoderRefusesInconsistentFrames",
          TestHostFrameDecoderRefusesInconsistentFrames);
  AddTest(tests, "TerminalHost/DecodersBoundALineCountByWhatTheyExpect",
          TestHostDecodersBoundALineCountByWhatTheyExpect);
  AddTest(tests, "TerminalHost/APaletteEntryCrossesTheWireAsAnEntry", TestAPaletteEntryCrossesTheWireAsAnEntry);
  AddTest(tests, "TerminalHost/InputEventsRoundTrip", TestInputEventsRoundTrip);
  AddTest(tests, "TerminalHost/ClientMirrorsTheHostAsItScrolls", TestClientMirrorsTheHostAsItScrolls);
  AddTest(tests, "TerminalHost/ClientMirrorsReverseVideo", TestClientMirrorsReverseVideo);
  AddTest(tests, "TerminalHost/ClientMirrorsThePointerShape", TestClientMirrorsThePointerShape);
  AddTest(tests, "TerminalHost/ClientMirrorsClearsAndRewrites", TestClientMirrorsClearsAndRewrites);
  AddTest(tests, "TerminalHost/ClearingTheScrollbackClearsTheClientsToo",
          TestClearingTheScrollbackClearsTheClientsToo);
  AddTest(tests, "TerminalHost/ClientMirrorsALogAboveAPinnedRow", TestClientMirrorsALogAboveAPinnedRow);
  AddTest(tests, "TerminalHost/ClientMirrorsTheAlternateScreen", TestClientMirrorsTheAlternateScreen);
  AddTest(tests, "TerminalHost/ClientMirrorsAResize", TestClientMirrorsAResize);
  AddTest(tests, "TerminalHost/CreditWindowWithholdsScrollbackAsOneCountedGap",
          TestCreditWindowWithholdsScrollbackAsOneCountedGap);
  AddTest(tests, "TerminalHost/AGapRuleOnScreenFillsWithTheHostLinesItWithheld",
          TestAGapRuleOnScreenFillsWithTheHostLinesItWithheld);
  AddTest(tests, "TerminalHost/AnOutageOnTheAlternateScreenLeavesTheHistoryItsOwnLines",
          TestAnOutageOnTheAlternateScreenLeavesTheHistoryItsOwnLines);
  AddTest(tests, "TerminalHost/AGapTheHostNoLongerHoldsIsAskedForOnce",
          TestAGapTheHostNoLongerHoldsIsAskedForOnce);
  AddTest(tests, "TerminalHost/AGrowingScreenTakesBackHostLinesFromAGapRule",
          TestAGrowingScreenTakesBackHostLinesFromAGapRule);
  AddTest(tests, "TerminalHost/HostModeInputBecomesSemanticEvents",
          TestHostModeInputBecomesSemanticEvents);
  AddTest(tests, "TerminalHost/PredictionIsDrawnThenConfirmed", TestPredictionIsDrawnThenConfirmed);
  AddTest(tests, "TerminalHost/ContradictedPredictionIsGoneAndSuppressesTheNext",
          TestContradictedPredictionIsGoneAndSuppressesTheNext);
  AddTest(tests, "TerminalHost/NothingIsPredictedWhereThePositionIsUnknown",
          TestNothingIsPredictedWhereThePositionIsUnknown);
  AddTest(tests, "TerminalHost/BellReachesTheClientOnce", TestHostBellReachesTheClientOnce);
  AddTest(tests, "TerminalHost/NotificationAndLinksReachTheClient",
          TestHostNotificationAndLinksReachTheClient);
  AddTest(tests, "TerminalHost/UnderlineColourReachesTheClient", TestHostUnderlineColourReachesTheClient);
  AddTest(tests, "TerminalHost/AnOutageLineOutlivesTheWholeScreenSentToAViewThatHadNone",
          TestAnOutageLineOutlivesTheWholeScreenSentToAViewThatHadNone);
  AddTest(tests, "TerminalHost/AnOutageLineOutlivesAScreenThatGrewMeanwhile",
          TestAnOutageLineOutlivesAScreenThatGrewMeanwhile);
  AddTest(tests, "TerminalHost/AScreenThatGrowsLaterLeavesTheOutageLineAboveIt",
          TestAScreenThatGrowsLaterLeavesTheOutageLineAboveIt);
  AddTest(tests, "TerminalHost/AnOutageLineOutlivesAFrameThatDoesNotFit", TestAnOutageLineOutlivesAFrameThatDoesNotFit);
  AddTest(tests, "TerminalHost/ALinkLostAgainBeforeAnyFrameIsOneOutage", TestALinkLostAgainBeforeAnyFrameIsOneOutage);
  AddTest(tests, "TerminalHost/AWholeScreenSentLaterKeepsWhatTheClientWrote",
          TestAWholeScreenSentLaterKeepsWhatTheClientWrote);
  AddTest(tests, "TerminalHost/AWholeScreenSentLaterSaysAgainWhichLinesAreNotReceived",
          TestAWholeScreenSentLaterSaysAgainWhichLinesAreNotReceived);
  AddTest(tests, "TerminalHost/AWholeScreenSentToAFullScreenProgramKeepsWhatTheClientWrote",
          TestAWholeScreenSentToAFullScreenProgramKeepsWhatTheClientWrote);
  AddTest(tests, "TerminalHost/TheEndOfAShellIsToldAfterItsLastOutput", TestTheEndOfAShellIsToldAfterItsLastOutput);
  AddTest(tests, "TerminalHost/ATerminalTheHostRefusedAtOnceIsNotRunning",
          TestATerminalTheHostRefusedAtOnceIsNotRunning);
  AddTest(tests, "TerminalHost/ModeChangeDuringABurstLeavesTheConfirmedScreenExact",
          TestModeChangeDuringABurstLeavesTheConfirmedScreenExact);
}

}
