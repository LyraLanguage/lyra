"""Unit tests for editors/generate.py and compare.py, and for the drift of the
committed files under editors/.

Here rather than in editors/ so that CI runs them with the other script tests.
Comparing the grammar with the reader needs a built lyra, so check.py's
`editors` check and a CI step do that (editors/compare.py).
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
        g, stack = generate.grammar(generate.read_names()), []
        return [(scope.removesuffix(".lyra"), found)
                for line in text.split("\n") for scope, found in compare.scan(g, line, stack)]

    def colours(self, text):
        """The words of `text` that are coloured, with their colour."""
        short = {"entity.name.function": "definition", "entity.name.function.builtin": "builtin",
                 "keyword.control": "keyword"}
        return [(found, short[scope]) for scope, found in self.scopes(text) if scope in short]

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

    def test_a_type_and_its_constructors_are_definitions(self):  # #476
        expected = [("type", "keyword"), ("Shape", "definition"), ("Circle", "definition"),
                    ("Rect", "definition"), ("unit", "definition"), ("deriving", "keyword")]
        one_line = "(type Shape (Circle radius) (Rect width height) (unit) (deriving Eq Repr))"
        self.assertEqual(self.colours(one_line), expected)
        self.assertEqual(self.colours(one_line.replace(" (", "\n  (")), expected)

    def test_fields_and_their_types_are_not_constructors(self):
        # `list` and `count` are built-ins' names, here a field's
        self.assertEqual(self.colours("(type T\n  (A (list Int) (count (Vec (Pair Int)))\n"
                                      "     other))"),
                         [("type", "keyword"), ("T", "definition"), ("A", "definition")])

    def test_uses_of_a_constructor_are_plain(self):
        self.assertEqual(self.colours("(type T (A x))\n(A 1)\n(match v ((A x) (car x)))"),
                         [("type", "keyword"), ("T", "definition"), ("A", "definition"),
                          ("match", "keyword"), ("car", "builtin")])

    def test_deriving_means_nothing_outside_a_type(self):
        self.assertEqual(self.colours("(deriving Eq)"), [])

    def test_a_type_form_ends_at_its_parenthesis(self):
        for text in ('(type T (A) # )\n  (B))\n(f (g))', '(type T (A (x ")")) (B))\n  (f (g))'):
            self.assertEqual([word for word, _ in self.colours(text)], ["type", "T", "A", "B"], text)

    def test_a_call_in_a_template_is_not_a_constructor(self):
        self.assertEqual(self.colours("`(type ,name ,(f x) (,c y) ,@(g z) (A))"),
                         [("type", "keyword"), ("A", "definition")])

    def test_a_paren_in_the_first_column_ends_an_unclosed_type_form(self):
        self.assertEqual(self.colours("(type T\n  (A (x Int)\n(define (f y) (g (car y)))"),
                         [("type", "keyword"), ("T", "definition"), ("A", "definition"),
                          ("define", "keyword"), ("car", "builtin")])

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
