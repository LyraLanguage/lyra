"""Unit tests for editors/generate.py and compare.py, and for the drift of the
committed files under editors/.

Here rather than in editors/ so that CI runs them with the other script tests.
Comparing the grammar with the reader needs a built lyra, so check.py's
`editors` check does that (editors/compare.py).
"""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "editors"))
import compare  # noqa: E402
import generate  # noqa: E402

ROW = "| [`{0}`](x.md#{0}) | {1} | Text. |\n"


class Committed(unittest.TestCase):
    def test_editor_files_are_up_to_date(self):
        files = generate.generate(generate.read_names())
        self.assertEqual(generate.stale(files), [],
                         "regenerate with: python editors/generate.py")


class Names(unittest.TestCase):
    def read(self, rows):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "index.md")
            with open(path, "w", encoding="utf-8") as f:
                f.write("| Name | Kind | Summary |\n| --- | --- | --- |\n" + rows)
            return generate.read_names(path)

    def test_a_new_special_form_needs_no_change_to_the_generator(self):
        names = self.read(ROW.format("type", "special form") + ROW.format("types", "function"))
        self.assertEqual(names["forms"], ["type"])
        g = generate.grammar(names)
        self.assertEqual(compare.scan(g, "(type x)")[1], ("keyword.control.lyra", "type"))

    def test_unknown_kind_is_refused(self):
        with self.assertRaises(SystemExit):
            self.read(ROW.format("Int", "type"))

    def test_table_without_rows_is_refused(self):
        with self.assertRaises(SystemExit):
            self.read("")

    def test_body_forms_that_left_the_table_drop_out(self):
        names = self.read(ROW.format("fn", "special form"))
        ftplugin = generate.vim_files(names)["vim/ftplugin/lyra.vim"]
        self.assertIn("lispwords=fn\n", ftplugin)


    def test_type_indents_as_a_body_once_it_is_a_form(self):  # #409
        names = self.read(ROW.format("type", "special form"))
        self.assertIn("lispwords=type\n", generate.vim_files(names)["vim/ftplugin/lyra.vim"])


class Stale(unittest.TestCase):
    def test_changed_missing_and_left_over_files(self):
        with tempfile.TemporaryDirectory() as d:
            os.makedirs(os.path.join(d, "vim"))
            for name, data in (("vim/same", b"a\r\n"), ("vim/changed", b"old\n"),
                               ("vim/left-over", b""), ("README.md", b"by hand\n")):
                with open(os.path.join(d, name), "wb") as f:
                    f.write(data)
            files = {"vim/same": "a\n", "vim/changed": "new\n", "vim/missing": "x\n"}
            self.assertEqual(generate.stale(files, d), ["vim/changed", "vim/left-over", "vim/missing"])


class Grammar(unittest.TestCase):
    """Cases the reader comparison can't see: which colour a token gets."""

    def scopes(self, text):
        g = generate.grammar(generate.read_names())
        return [(scope.removesuffix(".lyra"), found) for scope, found in compare.scan(g, text)]

    def test_names_of_definitions(self):
        self.assertIn(("entity.name.function", "f"), self.scopes("(fn f (x) x)"))
        self.assertIn(("entity.name.function", "xs"), self.scopes("(define xs 1)"))

    def test_fn_without_a_name_defines_nothing(self):  # #410
        self.assertNotIn("entity.name.function", [s for s, _ in self.scopes("(fn (x) x)")])

    def test_names_count_only_as_the_head(self):
        self.assertEqual(self.scopes("(car car)")[1:3],
                         [("entity.name.function.builtin", "car"), ("meta.symbol", "car")])

    def test_constructors_look_alike(self):  # `dict` is a special form, `set` a function
        self.assertEqual({self.scopes(f"({name})")[1][0] for name in ("dict", "set", "list", "doc")},
                         {"entity.name.function.builtin"})
        for name in ("dict", "set"):
            names = generate.read_names()
            self.assertNotIn(name, generate.heads(names)[0])
            self.assertIn(name, generate.heads(names)[1])

    def test_compare_sees_a_grammar_error(self):
        g = generate.grammar(generate.read_names())
        self.assertIsNone(compare.grammar_tokens(g, "(*(f))"))
        self.assertIsNone(compare.grammar_tokens(g, '"\\q"'))
        self.assertEqual(compare.grammar_tokens(g, "'() # c"), ["prefix", "nil"])

    def test_prefixes_are_written_out(self):
        self.assertEqual(compare.expand(["prefix", "prefix", "symbol", "(", "prefix", "nil", ")"]),
                         ["(", "symbol", "(", "symbol", "symbol", ")", ")",
                          "(", "(", "symbol", "nil", ")", ")"])


if __name__ == "__main__":
    unittest.main()
