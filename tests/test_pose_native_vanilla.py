"""test_pose_native.py for Vanilla: its histories and mistakes, a module of its own because one after the other takes minutes."""
import unittest

import test_pose_native as pose


@pose.needs_game
class PoseNativeVanillaTest(unittest.TestCase):
    history = pose.PoseNativeTest.history
    reject = pose.PoseNativeMutantTest.reject

    def test_history(self):
        self.history("vanilla", 0, 350)

    def test_history_more(self):
        self.history("vanilla", 350, 350)

    def test_mutants(self):
        self.reject("vanilla", pose.LEGACY_MUTANTS)


if __name__ == "__main__":
    unittest.main()
