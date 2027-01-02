# editors/: syntax highlighting for Lyra

Highlighting and Lisp-style indentation for `.lyra` files. Every file in the folders here is written by `generate.py` from the name table in [docs/reference/](../docs/reference/index.md), so change the script, not the files. Nothing is published to a marketplace (not before 1.0), so install from a checkout.

## Installing

**PyCharm and other JetBrains IDEs**
1. Settings (Ctrl+Alt+S) > Editor > TextMate Bundles.
2. Press **+** and choose the folder `editors\vscode` of your checkout (the VS Code folder is the bundle), then OK.

The IDE reads the folder where it is, so keep it there; after a `git pull` that changes it, restart the IDE. If `.lyra` files stay plain, check that the TextMate Bundles plugin is enabled and that Editor > File Types doesn't give `*.lyra` to another type. ([JetBrains' instructions](https://www.jetbrains.com/help/idea/textmate.html))

**VS Code**
Copy the folder `editors/vscode` to `%USERPROFILE%\.vscode\extensions\lyra` (Linux and macOS: `~/.vscode/extensions/lyra`) and restart VS Code.

**Vim and Neovim**
Copy the folder `editors/vim` to one of these, so that `syntax/` is directly inside the last `lyra`:
- Vim: `~/.vim/pack/lyra/start/lyra` (Windows: `%USERPROFILE%\vimfiles\pack\lyra\start\lyra`)
- Neovim: `~/.config/nvim/pack/lyra/start/lyra` (Windows: `%LOCALAPPDATA%\nvim\pack\lyra\start\lyra`)

Vim needs `syntax on` and `filetype plugin on` in its vimrc; Neovim has both.

**Emacs**
```elisp
(add-to-list 'load-path "/path/to/lyra/editors/emacs")
(require 'lyra-mode)
```
`M-x run-lyra` starts a REPL (set `lyra-program` if `lyra` isn't on your `PATH`); `C-M-x` sends it the form around point, and `C-c C-r` the region.

**Sublime Text**
Preferences > Browse Packages, then copy the folder `editors/sublime` there as `Lyra`.

## What gets coloured

Comments, strings, numbers, literals, quotes and spreads, text the reader would reject, the name in a definition, and built-in names at the head of a list. The files know only the built-in names: calls of your own functions, macros and constructors stay uncoloured.

In a `type` form, the type's name and each constructor's are definitions, coloured like the name after `define` or `fn`, and `deriving` is a keyword. The names after `deriving`, the fields and their types stay as they are elsewhere. Only this definition of a constructor is coloured: where it is used, in a call or a pattern, nothing on the page tells it from any other function, and Lyra has no rule that one starts with a capital letter.

Built-in names come in two colours. Keywords shape the program (`define`, `fn`, `if`, `let`, `match`, `and`, `or`, `quote`, `import`, ...). Everything else reads as a function, `set`, `list` and `dict` alike, whether or not the interpreter makes it a special form (`READS_AS_CALL` in `generate.py`). In the TextMate grammar they have the scope of a function's name, since JetBrains' default themes don't colour `support.function`; so a definition's name and a built-in look the same. JetBrains' themes leave operators, `'` and `*` among them, mostly plain.

Where they differ from the reader:
- An integer too large for 64 bits, and a NUL inside `@"..."`, aren't shown as errors.
- Parentheses that don't balance, and a quote with nothing after it, aren't marked.
- A constructor written on a different line from its `(` isn't coloured, nor is a type's name on a different line from `type`. A `(` in the first column ends a `type` form for colouring, so that one left unclosed while you type doesn't colour what follows.
- Emacs colours `@"..."` as a string, shows a string with a bad escape as an ordinary one, colours everything after an unclosed string as string up to the next quote, and can be misled by a `'`, `` ` ``, `,` or `\` in the middle of a name.
- Emacs doesn't colour a number or a literal written straight after `*` or `,@`.
- Vim's indentation counts parentheses inside `#` comments, so an unbalanced one there can shift the lines after it.
- In Vim and Emacs, a lone CR inside a file with other line endings doesn't end a comment.

## Changing them

```
python editors/generate.py                              # write the files
python editors/compare.py build-check/Debug/lyra.exe    # the grammar against the reader
```

`check.py`'s `editors` step runs both (`--check` for the first), and CI runs both too, on Linux and Windows. `compare.py` covers the TextMate grammar only: after a change to how the Vim or Emacs file lexes, try it in that editor.

The indentation list is `BODY_FORMS` in `generate.py`: the doc table doesn't say which forms have a body.
