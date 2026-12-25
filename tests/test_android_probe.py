import unittest

from android_probe import parse_program_result


class ParseProgramResultTests(unittest.TestCase):
    def test_extracts_program_status_and_output(self):
        output, code = parse_program_result("program output\nHOMM5_EXIT=0\n")
        self.assertEqual(output, "program output\n")
        self.assertEqual(code, 0)

    def test_missing_marker_is_a_transport_or_shell_failure(self):
        with self.assertRaisesRegex(AssertionError, "adb output") as error:
            parse_program_result("shell: connection lost\n", "adb failed\n")
        self.assertIn("connection lost", str(error.exception))
        self.assertIn("adb failed", str(error.exception))

    def test_timeout_exit_is_a_program_result(self):
        output, code = parse_program_result("HOMM5_EXIT=124\n")
        self.assertEqual(output, "")
        self.assertEqual(code, 124)


if __name__ == "__main__":
    unittest.main()
