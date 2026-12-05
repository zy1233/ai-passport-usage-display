"""Host test: the committed CJK font subsets cover every Chinese string in the usage UI."""

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import gen_usage_fonts as fonts  # noqa: E402


class StringLiteralTest(unittest.TestCase):
    def test_comments_and_char_literals_are_ignored(self):
        src = ('// 注释 "不算"\n'
               '/* 块注释 "也不算" */\n'
               'char c = \'"\';\n'
               'puts("今日 \\"引号\\" %s");  // 行尾 "注释"\n'
               'puts("a" "b");\n')
        self.assertEqual(fonts.string_literals(src), ['今日 \\"引号\\" %s', "a", "b"])

    def test_required_chars_from_sources(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "a.c").write_text('// 注释\nf("今日 OK");\n', encoding="utf-8")
            (root / "b.c").write_text('g("日期。");\n', encoding="utf-8")
            self.assertEqual(fonts.required_chars(root, ("a.c", "b.c")),
                             sorted("今日期。"))


class CoverageTest(unittest.TestCase):
    def test_committed_fonts_cover_ui_strings(self):
        self.assertEqual(fonts.check(), [])

    def test_known_ui_characters_are_present(self):
        text = (fonts.REPO / fonts.font_path(14)).read_text(encoding="utf-8")
        for ch in "今日用量限额重置会话一日。":
            self.assertIn(ord(ch), fonts.covered_codepoints(text), ch)

    def test_missing_glyph_is_reported(self):
        # U+9F98 is deliberately not in the inventory: the check must not pass vacuously.
        text = (fonts.REPO / fonts.font_path(14)).read_text(encoding="utf-8")
        self.assertEqual(fonts.missing_codepoints(text, [0x4ECA, 0x9F98]), [0x9F98])


if __name__ == "__main__":
    unittest.main()
