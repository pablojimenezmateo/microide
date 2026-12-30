"""The chrome-label oracle: which labels a raw byte may not appear in."""
import unittest

import microide_qa as q


def _reports(elements: list) -> list:
    app = q.App.__new__(q.App)
    said: list = []
    app.expect = lambda ok, message: said.append(message) if not ok else None
    app._check_chrome_utf8({"elements": elements})
    return said


def _item(menu: str, label: str) -> dict:
    return {"kind": "menu-item", "name": f"menu-item:{menu}/{label}", "label": label}


class ChromeLabelOracleTests(unittest.TestCase):
    def test_a_hidden_tab_named_in_raw_bytes_is_the_files_own_name(self) -> None:
        # Soak 3b967a58ad98: the tab overflow menu lists a file whose name is
        # Latin-1 bytes; the label is the name, whole.
        self.assertEqual(_reports([_item("Hidden Tabs", "caf\ufffd na\ufffdve    ")]), [])

    def test_a_raw_byte_in_a_menu_the_app_words_is_a_cut_label(self) -> None:
        said = _reports([_item("File", "Save \ufffd")])
        self.assertEqual(len(said), 1)
        self.assertIn("menu-item:File/Save \ufffd draws a label cut through a character", said[0])

    def test_a_menu_that_only_starts_like_the_tab_menu_is_still_chrome(self) -> None:
        self.assertEqual(len(_reports([_item("Hidden Tabs Too", "x\ufffd")])), 1)

    def test_a_tab_title_is_not_chrome(self) -> None:
        self.assertEqual(_reports([{"kind": "tab", "name": "tab:0", "label": "caf\ufffd"}]), [])

    def test_a_settings_value_is_what_was_typed_or_pasted(self) -> None:
        # Soak 26f3073aed21: Latin-1 text pasted into the field of a text setting.
        self.assertEqual(_reports([{"kind": "setting", "name": "setting:terminal.commands_to_skip_shell",
                                    "label": "caf\ufffd"}]), [])

    def test_it_reports_once_a_run(self) -> None:
        app = q.App.__new__(q.App)
        said: list = []
        app.expect = lambda ok, message: said.append(message) if not ok else None
        for _ in range(2):
            app._check_chrome_utf8({"elements": [_item("File", "Save \ufffd"), _item("Edit", "Undo \ufffd")]})
        self.assertEqual(len(said), 1)


if __name__ == "__main__":
    unittest.main()
