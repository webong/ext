"""Tests for check-doc-paths.py: it reports a missing path and leaves history and allowed paths."""
import importlib.util
import os
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("check_doc_paths", os.path.join(HERE, "check-doc-paths.py"))
check_doc_paths = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check_doc_paths)


class CheckDocPathsTest(unittest.TestCase):
    def run_on(self, text):
        with tempfile.TemporaryDirectory() as root:
            os.makedirs(os.path.join(root, "lib", "pledge", "src"))
            open(os.path.join(root, "lib", "pledge", "src", "host.c"), "w").close()
            os.makedirs(os.path.join(root, "docs"))
            with open(os.path.join(root, "docs", "page.md"), "w") as f:
                f.write(text)
            saved = check_doc_paths.ROOT
            check_doc_paths.ROOT = root
            try:
                return check_doc_paths.check("docs/page.md")
            finally:
                check_doc_paths.ROOT = saved

    def test_existing_paths_pass(self):
        self.assertEqual(self.run_on("See `lib/pledge/src/host.c:12` and `src/host.c`.\n"), [])

    def test_missing_path_is_reported(self):
        problems = self.run_on("See `lib/pledge/src/absent.c`.\n")
        self.assertEqual(len(problems), 1)
        self.assertIn("lib/pledge/src/absent.c", problems[0])

    def test_missing_link_is_reported(self):
        self.assertEqual(len(self.run_on("[absent](../lib/pledge/absent.md)\n")), 1)

    def test_history_is_not_a_claim(self):
        self.assertEqual(self.run_on("It was `lib/plugin/src/host.c` before.\n"), [])

    def test_historical_document_is_skipped(self):
        self.assertEqual(self.run_on("# Old\n\nStatus: historical.\n\nSee `lib/pledge/absent.c`.\n"), [])

    def test_code_fences_are_skipped(self):
        self.assertEqual(self.run_on("```\ncat lib/pledge/absent.c `lib/pledge/absent.c`\n```\n"), [])

    def test_allowed_paths_pass(self):
        self.assertEqual(self.run_on("The branch `dist/ext-ios` holds it.\n"), [])

    def test_unrooted_names_are_not_paths(self):
        self.assertEqual(self.run_on("The area `engine/pledge` and `ext-web/native`.\n"), [])


if __name__ == "__main__":
    unittest.main()
