"""Adopted tooling checks; application behavior lives in the project tests."""

import unittest

from scripts.common import ROOT, baseline_errors, load_config


class AdoptedToolingTests(unittest.TestCase):
    def test_repository_has_valid_baseline(self):
        self.assertEqual(baseline_errors(ROOT), [])

    def test_project_config_is_valid(self):
        config = load_config(ROOT)
        self.assertTrue(config["initialized"])


if __name__ == "__main__":
    unittest.main()
