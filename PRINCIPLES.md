# Decision principles

Ysanne's taste, as shown by her past decisions, written down so that a question which clearly follows from precedent can be settled without her. [coordinator.md](.claude/agents/coordinator.md) says how the coordinator uses this file (the "decided per principle" rule and its veto window). A genuinely new question still goes to Ysanne. So does any question two principles pull different ways on, or one this file only half covers.

Each principle cites where it comes from, so it can be checked. Quotes are Ysanne's own words. *Italics mark an inference*: a generalisation from her decisions rather than something she said, and the first thing to correct if it's wrong. Language-design principles already in DESIGN.md (Core Philosophy, Anti-Patterns to Avoid, Naming) apply too and aren't repeated here.

Principles are numbered so a comment can cite "per P4". Numbers are stable: a new principle takes the next number, and a removed one leaves a gap.

## Influences

Context for reading the principles, not rules in themselves, and **not an exhaustive list**: Lyra draws on many languages ("We've referred to *lots* of other languages for ideas", PR #125). DESIGN.md's **Language Influences** and **Anti-Patterns to Avoid** sections are the main list (including Ruby, APL, C# and others not repeated here). This section adds what the threads consulted each language for, with where. Quotes marked *(conversation)* come from Ysanne's discussion with the coordinator and aren't on GitHub.

- **Lisp in general:** its *form* is great, but its traditional *spellings* are not. `#t` for true and `;` for comments "don't look good on the screen" *(conversation)*. The visual nesting of parens is a known Lisp problem, and DESIGN.md's indentation syntax is the long-term answer.
- **Common Lisp:** the `%` prefix for internal helpers, adopted for Lyra's internals (#46). The `macroexpand-1`/`macroexpand` pair, which Lyra matched, then renamed to drop the `-1` jargon (PR #113, #117). Nested quasiquote semantics, including `,,@` (PR #190). DESIGN.md also warns: "CL has every feature under the sun, all with awful ugly syntax".
- **Scheme:** a guarantee of proper tail calls (#48), and `and`/`or` that return an operand's value (#48, option (c)). Only `false` and `nil` are falsy, for now (#64, shared with Clojure). DESIGN.md adds hygienic macros and a single namespace.
- **Clojure:** persistent dicts and sets on a hash trie with transients/builders (#31, #36; Lyra uses CHAMP, the refined HAMT). The spellings `true`/`false`/`nil` (DESIGN.md). `macroexpand` naming (#117).
- **Racket:** `expand-once`, the model for `expand-macro-once` (PR #113, #117). `#%` internal names were consulted for Lyra's internals (#46). `for-syntax` is the model for later phase separation (#40, #120). Syntax objects and the `read`/`read-syntax` split are options for source positions (#66, open).
- **Python:** naming, since "they got naming right most of the time" *(conversation)*. Python gave Lyra `dict` (#31), `repr` (#74), and an argument list with the script path at index 0 (#47). Bytes are not text (#19). `and`/`or` returning an operand "matches the behavior of Python and JS" (#48). `str` of a collection shows its members' `repr` (PR #187). A leading BOM is stripped, as `utf-8-sig` does (#180). The `r`/`b`/`f` string prefixes (#146).
- **Haskell:** the pure functional paradigm *(conversation)*. DESIGN.md adds "**Not**: Haskell-style purity enforcement". The lessons: no linked-list strings and no partial functions in the stdlib (#19). `MagicHash` was consulted for hiding internal names (#46). `foldr`/`foldl` argument order was copied from Haskell, then corrected when agents kept guessing wrong (#128).
- **Rust:** strings are UTF-8 with byte-offset slicing, and equality and ordering split into partial and total (#19, #17). Trait coherence: "Ultimately, my opinion is that Rust got this one right" (#19, #24). Rust-style **editions** keep compatibility after 1.0 (#19, PR #125). *`_` as a throwaway parameter (#65) matches Rust and others, but the comparison was the coordinator's.*
- **C:** "such a damn small language that does so much" *(conversation)*. It's also the compiler's first target (#40).
- **Go:** green threads in the style of goroutines, with structured concurrency to avoid Go's leaked goroutines (DESIGN.md Concurrency and Anti-Patterns, #18). The `lyra` command dispatches to subtools, as `go` does (DESIGN.md Tooling).
- **JavaScript/TypeScript:** mostly lessons in what not to do: inconsistent stdlib naming, and types bolted on afterwards (DESIGN.md). Its `and`/`or` behaviour backed #48.
- **Erlang, Elixir:** consulted on `match` semantics (#65, where repeated pattern names became an error rather than Erlang-style equality) and truthiness (#64).
- **Zig, Nim:** named as references (PR #125). Zig was consulted for multi-line strings (#146), module paths (#122) and structured concurrency (#18), and Nim for module paths (#122).
- **Lua:** simplicity, performance and clean C interop (DESIGN.md), and also a negative example. Assignment that creates globals: "Lua got this massively wrong" (#19).
- **Cue:** suggested for printing shared and cyclic structure, when that comes up (#74).

## Naming and spelling

**P1. One naming rule per kind of name, Python-flavoured.** Type and property predicates are `is-x`, relation predicates are plain verbs (`contains`, `starts-with`), conversions are named after the target type (`int`, `string`). No `x?` names: "I dislike the aesthetics of `x?`." (#99, DESIGN.md Naming)

**P2. `%` prefixes internal-only names**, and those names are hidden from users. "It's the character I least want for any other purpose." "I dislike the aesthetics of % but I will allow it for internals." (#46)

**P3. Lisp form, mainstream spellings.** Comments are `#` (#98), doc comments `##`, and there are no block comments (#103). *When a traditional Lisp spelling looks bad on screen and a mainstream one exists, prefer the mainstream one* (#99's `x?`, #103's `;`, `#t` above).

## Change and compatibility

**P4. No backwards-compatibility warts.** Rename or remove outright, with no deprecated aliases: "keeping it around is just a historical wart" (#117). This holds until 1.0. Ysanne: "I agree that backwards compatibility is extremely important. #19 plans Rust-style editions to ensure that we don't split the community over a breaking change. But we haven't declared version 1.0 yet, so it's not a concern. Until 1.0 hits, make breaking changes whenever." (PR #125) After 1.0, DESIGN.md's "Python 2→3" anti-pattern applies.

**P5. Fix the cause, not the workaround.** On a rule that kept `windows.h` away from `value.h`: "Why are we still playing this game? I think it would be better to rename things ... so that this name collision does not occur." (PR #55, leading to #56) On a stopgap for deep recursion: "Don't bother. Fix the root cause." (#48) "We shouldn't be using cstrings anymore if possible" (#45, also #42).

**P6. Do the simple consistent thing now, and plan the principled one for when its prerequisites exist.** Truthiness: "A now, then C later", once static types arrive (#64). Phase separation: "(i) for phase 1, (ii) after" (#40). Repeated names in `match`: an error now, an equality lint "later when we work on tooling" (#65). Read errors: "`missing` for now, plan to provide a richer error for later" (#45). Deep nesting: "(b) ... I expect we will achieve (c) eventually" (#54, also #44). *The later step gets written down (an issue, or a note on one) so it isn't lost.*

**P7. Build the machinery that's needed now.** APIs, generality and infrastructure wait for a use: "I only want enough functionality to write the compiler right now" (#44). "Keep it simple and add complexity when we need it" (#43). JSON waits until the LSP needs it (#98). The eval context stays opaque: "I don't currently expect any more behavior out of it than we have implemented" (PR #113). *This doesn't cover small, standard syntax that mainstream languages share* (see P18). Exponent syntax was first rejected (PR #92), then adopted (#128) because "I saw some agents trying to use it, e.g. `1e39` as a synonym for `inf`. Plus it's a common feature in other languages" (#189). Hex, octal and binary literals, digit separators (#128, PR #186) and `r`/`b` string prefixes (#146) were also adopted without a current use.

## Semantics

**P8. Prefer less-leaky abstractions over small performance wins**, and revisit if performance actually bites. A fresh prelude per eval context: "This makes for a less leaky abstraction, which I broadly am in favor of. If the performance becomes an issue, though I doubt it, we can revisit." (PR #113)

**P9. No user-facing `eval`.** "In every language I know of that contains user-facing `eval` it is considered bad style to use." Modules are how code extends code, so `eval-string` became internal too. (#46)

**P10. Static semantics where a compiler needs them, with exceptions for interactive use; the interpreter matches the compiler.** Macros are compile-time only (#120). `define` gets static block scope, but the REPL's top level may redefine (#121). Both decided on #40. "We want to make the interpreter's behavior match the compiler's intended behavior as closely as possible" (#141), hence eager macro expansion (PR #129). *When the interpreter's dynamic behaviour and a compiler's needs conflict, the compiler wins, and the REPL gets an explicit exception if interactive use needs one.*

**P11. Silent weirdness is worse than an error; catch mistakes early.** Out-of-range literals: "Wrapping is silently doing something weird" (#38). Unknown escapes (PR #51), a stray NUL "rather than silently truncating" (#75), literal newlines in `""` strings (#149), `(define _ ...)` (PR #71), `0X` and `12abc` (PR #186), and stray quote forms (#200) are all errors. Repeated parameter names: "I cannot conceive of a circumstance in which you would do this on purpose", caught "at definition time" (#65). When unsure, make it an error, because an error keeps the option open: "turning a parse error into a syntactically meaningful expression is not a breaking change" (PR #51). Weirdness is judged against what programmers expect, *and established standards set that expectation*. Float overflow gives `inf` (PR #186) because IEEE 754 specifies it, and "programmers with experience in nearly any other language would find it weird if we did something different"; disallowing `inf` is so uncommon "that the choice to disallow them is itself weird, albeit not silent" (#189). Int arithmetic wraps because hardware does: "most hardware wraps by default", and checking every operation for overflow "adds performance overhead". The alternative, a panic, is its own footgun: "calling `factorial(21) : u64` would crash your program" (#327, #19).

**P12. `repr` is exact; prettiness is someone else's job.** Floats print the shortest text that round-trips, accepting "some (0.1 + 0.2) = 0.30000000000000004 nonsense"; "the (future) pretty printer should round this appropriately" (PR #92). "It's important to distinguish between a serializing stringification (`repr` and `read`) vs a pretty-printing stringification" (#74, also PR #187).

## Errors

**P13. Errors should help.**
- Suggest a next step, such as `lyra doc` or a did-you-mean (PR #113, which led to #115), or that a literal is "too large for the assigned integer width" (#38).
- Include a source position: "I would like panic messages to include a source position if relevant" (PR #113).
- Say why: "Make sure the error message is clear on why this is an error" (PR #186), and point at the exact error (#45). A stack overflow prints a message rather than crashing (#48).
- Name the real cause. Deep nesting is a "Parse error", not a "Syntax error", "because it's a problem with the parser, not the written syntax per se" (PR #55).
- One shared message with an optional detail beats two unrelated messages for the same error (option (c) on PR #113, recorded on #115).

## Tests and tooling

**P14. Tests must be fast.** The target for the default suite is 5 s: "5 seconds would be a great target" (#110). Heavy tests may move to a separate tier, which still runs in CI: "The heavy ones are testing something real and important, but we don't need to run them every single time." (#110)

**P15. Don't add test dependencies or harnesses lightly.** Ysanne chose manual verification of the REPL's interactive behaviour over a pexpect-based test or new process primitives in Lyra: "A pexpect library (lyexpect?) would be pretty ambitious and we're not there yet." (PR #109) *The general rule, that manual verification is acceptable when the automated harness would be a new dependency or a project of its own, is an inference.*

**P16.** *(Removed: it was a workflow rule quoted from CLAUDE.md, not a decision of Ysanne's, and "it can just be an instruction in CLAUDE.md" (#189). CLAUDE.md still states it, and P20 covers her own words on the topic.)*

## Long term

**P17. Own the stack, except cryptography.** After the compiler, data structures and the like get written in Lyra, removing C dependencies where possible. "Obviously don't write cryptography code yourself." (#40) The C intrinsics are the minimum that Lyra code builds on: a supervision builtin, "after which we can write supervision code in Lyra" (#18). This is for dogfooding: "once we get optimizations in the compiler, we can make Lyra builtins as fast as C intrinsics anyway" (#327). What every program loads should be minimal too, because "we pay that price even if we don't use them" (#327); the rest lives in importable modules (#237). Tooling scripts are Python for now, and "it would be cute to rewrite these in Lyra" later (#198).

## Precedent and evidence

**P18. Follow established precedent; deviate only for a reason.** Ysanne's habitual first test is what other languages do ("I have been asking this quite frequently"), because "most ideas have been thought of before" (#189). `and`/`or` "matches the behavior of Python and JS" (#48). No literal newlines in strings, which "has precedent in C, Python, and others" (#149). A sign on a radix literal: "Do any other languages allow this? That's kind of weird" (PR #186), allowed once the answer was yes. Files written by ordinary tools just work, "for compatibility": CR line endings (#179) and a leading BOM (#180). *The precedent comes from whichever language has the settled answer (Common Lisp for nested quasiquote, PR #190; Rust for trait coherence, #19), not from a fixed favourite.* Its limit: "the adopted ideas must necessarily make sense given the rest of Lyra's design" (#189). *Precedent is a good first question and a weak last one: convergence isn't proof (shared ancestry and constraints, survivorship), and a language of median choices has no reason to exist. So start from what fits Lyra's goals and these principles, then use precedent, failures included, to find problems and to supply standard conventions* (coordinator, #189). DESIGN.md's anti-patterns are stated reasons to deviate.

**P19. Measure before optimising; verify before adopting.** "Leave this for now until profiling determines it's a problem" (PR #71). "What kind of performance are we seeing now? What would we expect with a generational collector?" (#59). "Collect data on the performance/memory usage tradeoffs" of GC settings (PR #68). On a technique from social media: "I don't want to add the entropy step without verifying it. ... How would we evaluate its effectiveness?" (#137)

**P20. Hand-rolled code is a stdlib gap.** "The use of explicit recursion here signals to me that we don't have enough stdlib functions" (PR #68). "The fact that it's written this way suggests we're missing several stdlib functions" (PR #68). "The stdlib should have an exponentiation function" (PR #68). "There is no list function. Let's implement this" (PR #113). Agents writing Lyra report such gaps under **Ergonomics** (CLAUDE.md), and "the stress tests in Lyra are great samples for finding ergonomics issues" (PR #68).

## Workflow

**P21. Enforce with mechanism, not instruction.** Wanting every PR current with `main`, Ysanne pointed to the GitHub setting and asked "How do we make sure that happens?" (PR #152). She made status checks strict (PR #154) and required the workflows (PR #125) and GC stress (PR #162). Identity checks test "if it matches my username, not that it isn't the agent app" (PR #142). Scripts for agents' routine steps eliminate "some decision points where an agent could make a mistake" (#133, #198). *This is a workflow principle, so it guides proposals; per [coordinator.md](.claude/agents/coordinator.md) it never settles a question by "Decided per".*
