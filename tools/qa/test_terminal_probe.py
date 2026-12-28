"""The probe reads a terminal's answers whatever else the terminal may rightly send."""

import os
import unittest

from terminal_probe import Terminal

MODE_ANSWER = r"\x1b\[\?1004;1\$y"


class AskTests(unittest.TestCase):
    def asked(self, sent: str, *came: str) -> list[str]:
        """What each of one `ask` per element of `came` returned, which came at once."""
        reads, writes = os.pipe()
        terminal = Terminal()
        terminal.input = reads
        terminal.output = os.open(os.devnull, os.O_WRONLY)
        try:
            answers = []
            for bytes_came in came:
                os.write(writes, bytes_came.encode())
                answers.append(terminal.ask(sent, MODE_ANSWER))
            return answers
        finally:
            for descriptor in (reads, writes, terminal.output):
                os.close(descriptor)

    def test_a_program_that_asked_for_focus_reports_may_get_one_around_its_answer(self) -> None:
        answer = "\x1b[?1004;1$y"
        for came in (["\x1b[I" + answer], [answer + "\x1b[I"], [answer, "\x1b[I" + answer], [answer + "\x1b[O", answer]):
            self.assertEqual(self.asked("\x1b[?1004h\x1b[?1004$p", *came), [answer] * len(came), came)

    def test_a_focus_report_nobody_asked_for_stays_in_the_answer(self) -> None:
        reported = "\x1b[I\x1b[?1004;1$y"
        reads, writes = os.pipe()
        os.write(writes, reported.encode())
        os.close(writes)
        terminal = Terminal()
        terminal.input, terminal.output = reads, os.open(os.devnull, os.O_WRONLY)
        try:
            self.assertEqual(terminal.ask("\x1b[?1004$p", MODE_ANSWER), reported)
        finally:
            os.close(terminal.input)
            os.close(terminal.output)


if __name__ == "__main__":
    unittest.main()
