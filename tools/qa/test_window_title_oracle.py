"""The state oracle's window title: what it compares the title bar with."""
import unittest

import microide_qa as q


def _findings(window_title: str, tab_title: str, dirty: bool = False) -> list:
    app = q.App.__new__(q.App)
    app.window = ""
    app.editor_state = lambda: {"groups": [{"focused": True,
                                            "tabs": [{"active": True, "title": tab_title, "dirty": dirty}]}]}
    return [said for _, said in app._window_title_findings({"windowTitle": window_title})]


class WindowTitleOracleTests(unittest.TestCase):
    def test_a_name_cut_inside_a_character_reads_the_same_in_the_title_and_on_the_tab(self) -> None:
        # Soak 7c09cac1f0a6: a file named 日本語 plus the first two bytes of a
        # three-byte character. The app's title marks each byte; the tab's raw
        # title, decoded here, marks the sequence once.
        tab = b"compare: \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81".decode("utf-8", errors="replace")
        self.assertEqual(tab.count("\ufffd"), 1)
        self.assertEqual(_findings("compare: 日本語\ufffd\ufffd \u2014 taskflow \u2014 microide", tab), [])

    def test_another_files_title_is_still_a_finding(self) -> None:
        self.assertEqual(_findings("b.txt \u2014 taskflow \u2014 microide", "a.txt"),
                         ["the window is titled 'b.txt \u2014 taskflow \u2014 microide'; the active tab is 'a.txt'"])

    def test_a_name_that_differs_past_the_bad_bytes_is_still_a_finding(self) -> None:
        self.assertEqual(len(_findings("caf\ufffd\ufffdx \u2014 p \u2014 microide", "caf\ufffdy")), 1)

    def test_an_unsaved_tab_wants_the_dot(self) -> None:
        self.assertEqual(len(_findings("a.txt \u2014 p \u2014 microide", "a.txt", dirty=True)), 1)
        self.assertEqual(_findings("\u25cf a.txt \u2014 p \u2014 microide", "a.txt", dirty=True), [])

    def test_a_saved_tab_wants_none(self) -> None:
        self.assertEqual(len(_findings("\u25cf a.txt \u2014 p \u2014 microide", "a.txt")), 1)


if __name__ == "__main__":
    unittest.main()
