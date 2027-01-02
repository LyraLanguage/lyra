# doc/: documentation lookup (#98)

`lyra doc NAME`, `lyra doc --all`, `(doc name)` and the generated [docs/reference/](../../docs/reference/index.md) all read the same docs. `doc.c` looks them up and prints them; `doc_builtins.c` is the table of built-in docs.

## Rules
- **Every built-in needs an entry in `doc_builtins.c`:** every name the prelude binds (C intrinsics and Lyra definitions alike), plus the reader's literals. `test_doc` fails for a global binding without one, a kind that doesn't match the binding, a signature on a Lyra definition or a missing one on an intrinsic, and a summary over 120 characters or without a final period.
- **Internal `%` names must not have an entry.** `doc_is_internal` keeps them out of `--all`, the reference and suggestions.
- **An intrinsic function's signature states its exact arity** (#284): one line per accepted argument count, `*rest` for "any number" (so `(list *items)`, since `(list)` is valid). `test_signatures_match_arity` calls every intrinsic one argument below and above the documented range and expects an arity panic ending `but got <n>` (use `expect_arity`), and expects no arity panic inside the range. Special forms aren't checked.
- **Regenerate the reference after changing any doc:** `lyra doc --markdown docs/reference`. `cli_process_test` and `.claude/bin/check.py` fail if the committed copy differs. Then, if a name or kind changed, `python editors/generate.py`: the editor files are generated from the reference. A new special form that only builds a value, as `dict` does, also goes into `READS_AS_CALL` there, or it is coloured as a keyword and nothing fails.
- **Text format:** a one-line summary ending in a period, a blank line, then detail. Paragraphs are separated by blank lines, `- ` starts a list item, backticks mark code. Don't pre-wrap lines: the terminal printer wraps at 80 columns and Markdown reflows. Backticked text that exactly names a documented binding becomes a link in the reference.
- **Kinds:** `function`; `macro` (derived); `special form` (an intrinsic macro); `value` (anything else bound); `literal` (reader syntax for a value, never bound: `true`, `nil`, `inf`, ...).
- **Which names are listed:** `--all` and the reference list the bindings of the prelude's root, so user code never shows up there. A "Did you mean" suggestion searches every frame from the caller's up to the root (`all_names`), so at the REPL it offers the session's own names too, since user code runs in a frame under the root (#286).
- **GC:** lookup and printing allocate strings and lists, so follow the rooting rule in [../gc/README.md](../gc/README.md#the-rooting-rule).

## How it works
- Docs belong to the value: `Callable` has a `doc` slot and, for intrinsics, a `signature` slot (one form per line), both GC-traced. `prelude()` ends with `doc_attach_builtins`, which copies each table entry onto its callable, so `(define first car)` shares `car`'s docs and redefining `map` replaces them. `doc_set` attaches a doc to a callable.
- A derived callable's parameter list is rendered from its `params`, so a user function shows its signature with no doc written.
- Values (`missing`), the reader's literals (`true`, `false`, `nil`, `inf`, `-inf`, kind `literal`, unbound) have no callable, so lookup reads them from the table by name. `(doc true)` gets the literal's value and looks its spelling up (`value_literal_name`).
- `(doc name)` is a special form: it looks `name` up in the caller's scope and prints through the `print` stream. An unknown name gets the same "did you mean" list as the CLI (edit distance, then substring).
- The reference is one Markdown file per group plus `index.md`. Anchors spell punctuation out (`<=` is `#lt-eq`; `doc_anchor`).
- Part 2 will attach a `##` comment before a definition as its doc (#103 Q6; how it survives macro expansion is #252) and move the prelude's Lyra definitions' docs into such comments. Until then the reader treats `##` as an ordinary comment.
