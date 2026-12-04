from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from package_docs import package_docs


class PackageDocsTests(unittest.TestCase):
    def test_zip_uses_portable_names_and_keeps_search_assets(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            html = root / "html"
            (html / "search").mkdir(parents=True)
            (html / "index.html").write_text("docs", encoding="utf-8")
            (html / "search" / "searchdata.js").write_text("search", encoding="utf-8")
            archive = root / "package.zip"
            self.assertEqual(package_docs(html, archive), 2)
            with zipfile.ZipFile(archive) as zf:
                self.assertIsNone(zf.testzip())
                self.assertEqual(set(zf.namelist()), {"index.html", "search/searchdata.js"})
                self.assertTrue(all("\\" not in name for name in zf.namelist()))
                target = root / "extract"
                zf.extractall(target)
            self.assertEqual((target / "search" / "searchdata.js").read_text(encoding="utf-8"), "search")

    def test_requires_generated_index(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            with self.assertRaises(ValueError):
                package_docs(root, root / "bad.zip")


if __name__ == "__main__":
    unittest.main()
