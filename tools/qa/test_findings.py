"""A redraw-verifier finding's signature tells its defects apart."""
import unittest

import findings as fnd

SURFACES = {"editorSurface": [0, 24, 1440, 850]}


def stale(bbox: str, first: str, clips: str, scale: str = "") -> str:
    return (f"QA-STALE frame=1 reason=event-partial pixels=9 bbox={bbox} first={first} "
            f"clips={clips}" + (f" scale={scale}" if scale else ""))


class ReplayPrefixTests(unittest.TestCase):
    def test_a_replay_names_the_same_finding_the_run_did(self):
        # Soak 3f4a5a06d599: the run prefixes "after monkey step 118:", a replay
        # "after {<the action as JSON>}:" -- its colons stopped the prefix pattern,
        # the two hashed apart, and the minimizer and the fix verification
        # (minimize.py --signature) never saw the finding they replayed come back.
        run = "after monkey step 118: the active tab 'crlf.txt' and its buffer disagree about unsaved changes (dirty: True)"
        replay = ('after {"key": "ctrl+shift+t", "t": 1767689.148}: the active tab \'crlf.txt\' and its buffer '
                  'disagree about unsaved changes (dirty: True)')
        self.assertEqual(fnd.signature("state", run), fnd.signature("state", replay))

    def test_a_click_with_a_nested_list_too(self):
        run = "after monkey step 9: the clean buffer of a.txt differs from its file on disk"
        replay = ('after {"click": [414, 43], "button": 1, "clicks": 1, "modifiers": ["ctrl"], "t": 1.5}: '
                  'the clean buffer of a.txt differs from its file on disk')
        self.assertEqual(fnd.signature("data", run), fnd.signature("data", replay))


class UnansweredRequestTests(unittest.TestCase):
    def test_a_request_that_got_no_reply_is_one_finding_whatever_its_text(self):
        # Soak 9daeba65b695, d3bf2011a5d5: a typed text past the quote mask's 200
        # characters kept its own signature.
        short = "step 12: 'query \'ui\'' got no reply: timed out"
        typed = "step 636: 'type \"" + "word " * 80 + "\"' got no reply: timed out"
        wide = "step 1144: 'type " + "你好" * 150 + "' got no reply: timed out"
        self.assertEqual(fnd.describe("expect", typed), "expect: <q> got no reply: timed out")
        self.assertEqual({fnd.signature("expect", message) for message in (short, typed, wide)},
                         {fnd.signature("expect", "'x' got no reply: timed out")})

    def test_other_long_quotes_keep_their_text(self):
        long_quote = "the title is '" + "t" * 300 + "' and no tab has it"
        self.assertIn("t" * 100, fnd.normalize(long_quote))
        self.assertNotEqual(fnd.signature("state", long_quote),
                            fnd.signature("state", long_quote.replace("t" * 300, "u" * 300)))


class OverrunSignatureTests(unittest.TestCase):
    def test_an_overrun_keys_on_its_element_not_its_coordinates(self):
        # clip-discipline D5: one element drawing past itself is one defect
        # wherever its tab sat; another element is another.
        a = fnd.signature("log", "QA-OVERRUN frame=12 element=tab rect=121,27,9,32 draw=-3,-3,7,7")
        b = fnd.signature("log", "QA-OVERRUN frame=907 element=tab rect=400,27,60,32 draw=455,30,9,20")
        c = fnd.signature("log", "QA-OVERRUN frame=12 element=tab-overflow rect=121,27,9,32 draw=-3,-3,7,7")
        self.assertEqual(a, b)
        self.assertNotEqual(a, c)
        # The logical rects and scale the line carries for diagnosis do not split it.
        d = fnd.signature("log", "QA-OVERRUN frame=5 element=tab rect=1,2,3,4 draw=5,6,7,8 "
                                 "logical=1.000,2.000,3.000,4.000 draw-logical=5.000,6.000,7.000,8.000 "
                                 "scale=1.250,1.250")
        self.assertEqual(a, d)


class OverdamageSignatureTests(unittest.TestCase):
    SURFACES = {"sidebar": [0, 24, 288, 850], "editorSurface": [288, 24, 1152, 850]}
    ELEMENTS = [{"name": "row:tree/3/main.cpp", "rect": [0, 100, 288, 20]},
                {"name": "button:search/replace-all", "rect": [200, 60, 24, 24]}]

    @staticmethod
    def line(rect: str, frame: int = 9, reason: str = "scheduled-partial") -> str:
        return f"QA-OVERDAMAGE frame={frame} reason={reason} frames=60 rect={rect} scale=1.25"

    def sig(self, detail: str) -> str:
        return fnd.signature("log", detail, "", fnd.paint_context(detail, self.SURFACES, self.ELEMENTS))

    def test_one_defect_per_place_whatever_the_frame_and_the_rect(self):
        # derived-damage 5.4: the same row repainted for nothing is one finding
        # whichever frame noticed and however the rect was rounded.
        self.assertEqual(self.sig(self.line("0,100,288,20")), self.sig(self.line("2,101,280,18", frame=4711)))
        self.assertEqual(fnd.paint_context(self.line("0,100,288,20"), self.SURFACES, self.ELEMENTS),
                         "sidebar|row:tree")

    def test_another_element_surface_or_reason_is_another_defect(self):
        row = self.sig(self.line("0,100,288,20"))
        self.assertNotEqual(row, self.sig(self.line("200,60,24,24")))
        self.assertNotEqual(row, self.sig(self.line("600,300,40,20")))
        self.assertNotEqual(row, self.sig(self.line("0,100,288,20", reason="prepared")))
        self.assertEqual(fnd.paint_context(self.line("600,300,40,20"), self.SURFACES, self.ELEMENTS),
                         "editorSurface|-")

    def test_a_stale_frame_keeps_its_own_context(self):
        detail = stale("10,30,5,5", "10,30", "0,24,100,100")
        self.assertEqual(fnd.paint_context(detail, SURFACES), fnd.stale_context(detail, SURFACES))
        self.assertEqual(fnd.paint_context("undo: 3 undo(s) changed the text", SURFACES), "")


class StaleSignatureTests(unittest.TestCase):
    def test_clip_relation(self):
        # The soak's 49a23ffecdf7 held all three of these under one signature.
        self.assertEqual(fnd.stale_clip_relation(stale("703,152,1,9", "703,152", "325,85,378,160")),
                         "clip-edge")
        self.assertEqual(fnd.stale_clip_relation(stale("434,81,206,96", "483,81", "0,0,214,26")),
                         "outside")
        self.assertEqual(fnd.stale_clip_relation(stale("10,30,5,5", "10,30", "0,24,100,100")),
                         "in-clip")
        self.assertEqual(fnd.stale_clip_relation("data: not a stale frame"), "")

    def test_the_number_of_clips_does_not_split_a_defect(self):
        one = stale("434,81,206,96", "483,81", "0,0,214,26")
        three = stale("434,81,206,96", "483,81", "0,0,214,26;300,0,10,10;600,40,8,8")
        self.assertEqual(fnd.signature("log", one), fnd.signature("log", three))
        self.assertEqual(fnd.normalize(three, "log").count("clips="), 1)

    def test_one_signature_per_defect_shape(self):
        edge = stale("703,152,1,9", "703,152", "325,85,378,160")
        missing = stale("434,81,206,96", "483,81", "0,0,214,26")
        sig = lambda d: fnd.signature("log", d, "", fnd.stale_context(d, SURFACES))  # noqa: E731
        self.assertNotEqual(sig(edge), sig(missing))
        # The same defect elsewhere in the frame keeps its signature.
        self.assertEqual(sig(edge), sig(stale("1151,458,1,32", "1151,458", "0,24,1151,825")))

    def test_device_pixels_are_set_against_logical_rects(self):
        # Soak 0c1b56e84217's banner sighting at density 2: bbox and first are
        # device pixels, the clips and surfaces logical. Unscaled, the box's centre
        # (1249,202) fell outside every surface and its first pixel outside the
        # clips it sits just under.
        line = stale("578,172,1342,60", "578,172", "0,0,960,86;289,301,671,239", "2")
        self.assertEqual(fnd.stale_surface(line, {"editorSurface": [289, 60, 671, 480]}),
                         "editorSurface")
        self.assertEqual(fnd.stale_clip_relation(line), "clip-edge")
        self.assertEqual(fnd.stale_scale(stale("1,1,1,1", "1,1", "none")), 1.0)
        self.assertEqual(fnd.stale_scale(stale("1,1,1,1", "1,1", "none", "1.25")), 1.25)

    def test_two_controls_on_one_surface_are_two_defects(self):
        # Soak 250931ec505a (640x480 at ui.scale 3) held both of these: Replace
        # All left lit under a toast, and a split pane's scrollbar drawn over the
        # sidebar's edge. Same surface, same clip relation, same shape.
        surfaces = {"sidebar": [0, 25, 120, 83], "editorSurface": [121, 86, 92, 50]}
        elements = [
            {"name": "button:search/replace-all", "rect": [76, 107, 34, 20]},
            {"name": "field:search/query", "rect": [10, 83, 100, 20]},
            {"name": "sidebar-view:search", "rect": [36, 29, 22, 19]},
        ]
        lit = stale("228,321,102,3", "228,321", "121,24,93,85", "3")
        spill = stale("351,264,12,108", "351,264", "121,24,93,115", "3")
        sig = lambda d: fnd.signature("log", d, "", fnd.stale_context(d, surfaces, elements))  # noqa: E731
        self.assertEqual(fnd.stale_element(lit, elements), "button:search/replace-all")
        self.assertEqual(fnd.stale_element(spill, elements), "-")
        self.assertNotEqual(sig(lit), sig(spill))
        # Without the elements (an older `ui` answer) the context is what it was.
        self.assertEqual(fnd.stale_context(lit, surfaces), "sidebar|outside|area")

    def test_element_keys_drop_what_differs_between_runs(self):
        self.assertEqual(fnd.element_key("button:search/replace-all"), "button:search/replace-all")
        self.assertEqual(fnd.element_key("scrollbar:editor/vertical#2"), "scrollbar:editor/vertical")
        self.assertEqual(fnd.element_key("tab:0/a.txt"), "tab")
        self.assertEqual(fnd.element_key("close-tab/3/notes.md".replace("/", ":", 1)), "close-tab")
        self.assertEqual(fnd.element_key("row:tree/src/main.cpp"), "row:tree")
        self.assertEqual(fnd.element_key("menu-item:File/Open Recent"), "menu-item:File")
        self.assertEqual(fnd.element_key("divider:editor/0"), "divider:editor")

    def test_the_label_names_the_context(self):
        self.assertTrue(fnd.describe("log", "QA-STALE frame=1", "sidebar|outside|area|-")
                        .startswith("log: [sidebar|outside|area|-] QA-STALE"))
        self.assertEqual(fnd.describe("undo", "3 undo(s)"), "undo: <n> undo(s)")

    def test_a_layout_finding_keys_on_its_elements_stable_part(self):
        a = "overlap: panel-tab:Git [10, 20, 30, 40] overlaps button:close-tab/3/tabs.txt [1, 2, 3, 4]"
        b = "overlap: panel-tab:Git [11, 21, 30, 40] overlaps button:close-tab/1/*trailing-ws.txt [5, 6, 7, 8]"
        self.assertEqual(fnd.signature("overlap", a), fnd.signature("overlap", b))
        self.assertIn("button:close-tab", fnd.describe("overlap", a))
        # Another pair of controls is another defect.
        c = "overlap: panel-tab:Git [10, 20, 30, 40] overlaps button:search/replace-all [1, 2, 3, 4]"
        self.assertNotEqual(fnd.signature("overlap", a), fnd.signature("overlap", c))

    def test_a_window_size_is_not_hex(self):
        one = "bounds: button:merge/prev [1, 2, 3, 4] leaves the 640x480 window"
        two = "bounds: button:merge/prev [1, 2, 3, 4] leaves the 1024x700 window"
        self.assertEqual(fnd.signature("bounds", one), fnd.signature("bounds", two))
        self.assertIn("<n>x<n> window", fnd.describe("bounds", one))
        self.assertIn("<hex>", fnd.normalize("crash at 0x7ffd1234"))

    def test_other_findings_have_no_context(self):
        self.assertEqual(fnd.stale_context("undo: 3 undo(s) changed the text", SURFACES), "")


if __name__ == "__main__":
    unittest.main()
