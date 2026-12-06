# Decision principles

Ysanne's taste, as shown by her past decisions, written down so that a question which clearly follows from precedent can be settled without her. CLAUDE.md says how the coordinator uses this file (the "decided per principle" rule and its veto window). A genuinely new question still goes to Ysanne. So does any question two principles pull different ways on, or one this file only half covers.

Each principle cites where it comes from, so it can be checked. Quotes are Ysanne's own words. *Italics mark an inference*: a generalisation from her decisions rather than something she said, and the first thing to correct if it's wrong. Language-design principles already in DESIGN.md (Core Philosophy, Anti-Patterns to Avoid, Naming) apply too and aren't repeated here.

Principles are numbered so a comment can cite "per P4". Numbers are stable: a new principle takes the next number, and a removed one leaves a gap.

## Influences

Context for reading the principles, not rules in themselves, and **not an exhaustive list**: Lyra draws on many languages ("We've referred to *lots* of other languages for ideas", PR #125). DESIGN.md's **Language Influences** and **Anti-Patterns to Avoid** sections are the main list (including Ruby, APL, C# and others not repeated here). This section adds what the threads consulted each language for, with where. Quotes marked *(conversation)* come from Ysanne's discussion with the coordinator and aren't on GitHub.

- **Lisp in general:** its *form* is great, but its traditional *spellings* are not. `#t` for true and `;` for comments "don't look good on the screen" *(conversation)*. The visual nesting of parens is a known Lisp problem, and DESIGN.md's indentation syntax is the long-term answer.
- **Common Lisp:** the `%` prefix for internal helpers, adopted for Lyra's internals (#46). The `macroexpand-1`/`macroexpand` pair, which Lyra matched, then renamed to drop the `-1` jargon (PR #113, #117). `#| |#` block comments (#103). DESIGN.md also warns: "CL has every feature under the sun, all with awful ugly syntax".
- **Scheme:** a guarantee of proper tail calls (#48), and `and`/`or` that return an operand's value (#48, option (c)). Only `false` and `nil` are falsy, for now (#64, shared with Clojure). DESIGN.md adds hygienic macros and a single namespace.
- **Clojure:** persistent dicts and sets on a hash trie with transients/builders (#31, #36; Lyra uses CHAMP, the refined HAMT). The spellings `true`/`false`/`nil` (DESIGN.md). `macroexpand` naming (#117).
- **Racket:** `expand-once`, the model for `expand-macro-once` (PR #113, #117). `#%` internal names were consulted for Lyra's internals (#46). `for-syntax` is the model for later phase separation (#40, #120). Syntax objects and the `read`/`read-syntax` split are options for source positions (#66, open).
- **Python:** naming, since "they got naming right most of the time" *(conversation)*. Python gave Lyra `dict` (#31), `repr` (#74), and an argument list with the script path at index 0 (#47). Bytes are not text (#19). `and`/`or` returning an operand "matches the behavior of Python and JS" (#48).
- **Haskell:** the pure functional paradigm *(conversation)*. DESIGN.md adds "**Not**: Haskell-style purity enforcement". The lessons: no linked-list strings and no partial functions in the stdlib (#19). `MagicHash` was consulted for hiding internal names (#46).
- **Rust:** strings are UTF-8 with byte-offset slicing, and equality and ordering split into partial and total (#19, #17). Trait coherence: "Ultimately, my opinion is that Rust got this one right" (#19, #24). Rust-style **editions** keep compatibility after 1.0 (#19, PR #125). *`_` as a throwaway parameter (#65) matches Rust and others, but the comparison was the coordinator's.*
- **C:** "such a damn small language that does so much" *(conversation)*. It's also the compiler's first target (#40).
- **Go:** green threads in the style of goroutines, with structured concurrency to avoid Go's leaked goroutines (DESIGN.md Concurrency and Anti-Patterns, #18). The `lyra` command dispatches to subtools, as `go` does (DESIGN.md Tooling).
- **JavaScript/TypeScript:** mostly lessons in what not to do: inconsistent stdlib naming, and types bolted on afterwards (DESIGN.md). Its `and`/`or` behaviour backed #48.
- **Erlang, Elixir:** consulted on `match` semantics (#65, where repeated pattern names became an error rather than Erlang-style equality) and truthiness (#64).
- **Zig, Nim:** also among the languages Ysanne names as references (PR #125). No thread has drawn on them yet.
- **Lua:** simplicity, performance and clean C interop (DESIGN.md), and also a negative example. Assignment that creates globals: "Lua got this massively wrong" (#19).

## Naming and spelling

**P1. One naming rule per kind of name, Python-flavoured.** Type and property predicates are `is-x`, relation predicates are plain verbs (`contains`, `starts-with`), conversions are named after the target type (`int`, `string`). No `x?` names: "I dislike the aesthetics of `x?`." (#99, DESIGN.md Naming)

**P2. `%` prefixes internal-only names**, and those names are hidden from users. "It's the character I least want for any other purpose." (#46)

**P3. Lisp form, mainstream spellings.** Line comments are `#`, block comments `#| |#` (#98, #103). *When a traditional Lisp spelling looks bad on screen and a mainstream one exists, prefer the mainstream one* (#99's `x?`, #103's `;`, `#t` above).

## Change and compatibility

**P4. No backwards-compatibility warts.** Rename or remove outright, with no deprecated aliases: "keeping it around is just a historical wart" (#117). This holds until 1.0. Ysanne: "I agree that backwards compatibility is extremely important. #19 plans Rust-style editions to ensure that we don't split the community over a breaking change. But we haven't declared version 1.0 yet, so it's not a concern. Until 1.0 hits, make breaking changes whenever." (PR #125) After 1.0, DESIGN.md's "Python 2→3" anti-pattern applies.

**P5. Fix the cause, not the workaround.** On a rule that kept `windows.h` away from `value.h`: "Why are we still playing this game? I think it would be better to rename things ... so that this name collision does not occur." (PR #55, leading to #56)

**P6. Do the simple consistent thing now, and plan the principled one for when its prerequisites exist.** Truthiness: "A now, then C later", once static types arrive (#64). Phase separation: "(i) for phase 1, (ii) after" (#40). Repeated names in `match`: an error now, an equality lint "later when we work on tooling" (#65). *The later step gets written down (an issue, or a note on one) so it isn't lost.*

**P7. Build what's needed now.** No exponent syntax: "Not a feature, in my opinion. ... I do not see it in practice" (PR #92). JSON waits until the LSP needs it (#98). The eval context stays opaque: "I don't currently expect any more behavior out of it than we have implemented" (PR #113).

## Semantics

**P8. Prefer less-leaky abstractions over small performance wins**, and revisit if performance actually bites. A fresh prelude per eval context: "This makes for a less leaky abstraction, which I broadly am in favor of. If the performance becomes an issue, though I doubt it, we can revisit." (PR #113)

**P9. No user-facing `eval`.** "In every language I know of that contains user-facing `eval` it is considered bad style to use." Modules are how code extends code, so `eval-string` became internal too. (#46)

**P10. Static semantics where a compiler needs them, with exceptions for interactive use.** Macros are compile-time only (#120). `define` gets static block scope, but the REPL's top level may redefine (#121). Both decided on #40. *When the interpreter's dynamic behaviour and a compiler's needs conflict, the compiler wins, and the REPL gets an explicit exception if interactive use needs one.*

**P11. Catch mistakes early: an error at definition time beats silent acceptance.** Repeated parameter names are an error, because "I cannot conceive of a circumstance in which you would do this on purpose", and it is caught "at definition time" (#65).

**P12. `repr` is exact; prettiness is someone else's job.** Floats print the shortest text that round-trips, accepting "some (0.1 + 0.2) = 0.30000000000000004 nonsense"; "the (future) pretty printer should round this appropriately" (PR #92).

## Errors

**P13. Errors should help.**
- Suggest a next step, such as `lyra doc` or a did-you-mean (PR #113, which led to #115).
- Include a source position: "I would like panic messages to include a source position if relevant" (PR #113).
- Name the real cause. Deep nesting is a "Parse error", not a "Syntax error", "because it's a problem with the parser, not the written syntax per se" (PR #55).
- One shared message with an optional detail beats two unrelated messages for the same error (option (c) on PR #113, recorded on #115).

## Tests and tooling

**P14. Tests must be fast.** The default suite runs in about 5 s. Heavy tests may move to a separate tier, which still runs in CI: "The heavy ones are testing something real and important, but we don't need to run them every single time." (#110)

**P15. Don't add test dependencies or harnesses lightly.** Ysanne chose manual verification of the REPL's interactive behaviour over a pexpect-based test or new process primitives in Lyra: "A pexpect library (lyexpect?) would be pretty ambitious and we're not there yet." (PR #109) *The general rule, that manual verification is acceptable when the automated harness would be a new dependency or a project of its own, is an inference.*

**P16. Agents report rough edges; they don't fix them in passing.** "Ysanne wants to hear about these. Don't fix them in passing, since they're usually design questions." (CLAUDE.md, quoted from its wording rather than hers.) Every PR lists them under **Ergonomics**.

## Long term

**P17. Own the stack, except cryptography.** After the compiler, data structures and the like get written in Lyra, removing C dependencies where possible. "Obviously don't write cryptography code yourself." (#40)
