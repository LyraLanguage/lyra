# types/: values, equality, hashing and printing

`value.h` defines `Value` and every type tag; one file per type holds its constructors and accessors. Also here: `champ.c` (the dict/set trie), `hash.c` (SipHash), `value_hash.c` (what each type hashes), `repr.c` (printing), `decimal.c` (decimal to double), `ascii.h` (character classes for source text), and `srcpos.c` (source positions). Values are GC objects: see [../gc/README.md](../gc/README.md) before allocating one.

## Adding or changing a type
A new type touches all of these, or they drift apart:
- `value.h`'s `ValueType` (prefixed `TYPE_`, see "Names" below and [../platform/README.md](../platform/README.md#rules)) and a constructor here.
- `gc_trace` in gc/gc.c if it holds GC pointers.
- `values_equal` (value.c): different types are never equal.
- `value_hash.c`: `a = b` must imply `hash(a) == hash(b)`. A type without total equality (functions, macros) must be rejected by `value_unhashable_part`.
- `repr.c`, and `append_string_form` in builtins/intrinsics.c if `string` should convert it differently.
- The type predicates and `doc/doc_builtins.c`.

## Rules
- **Names:** enum constants and other globals carry a prefix (`TYPE_INT`, `GC_CONS`), because `value.h` must share a translation unit with `windows.h`; the rule is in [../platform/README.md](../platform/README.md#rules).
- **Truthiness goes through `is_truthy`** (boolean.c): only `false` and `nil` are falsy. Don't test `FALSE`/`NIL` inline; this is expected to become strict booleans (#64), and one helper keeps that change in one place.
- **Equality is `values_equal`,** used by `=`, `match` and dict/set keys alike, so they can't drift apart. Strings compare by length and bytes (NULs included), never `strcmp`.
- **Symbols:** `as_symbol` holds the identity key. An interned symbol's key is its name; an uninterned one (`gensym`, `unique`) is `name '\0' <serial>`, so no interned name can equal it (interned names never contain NUL, which `symbol` enforces). Compare with `symbol_eq`, recognize keywords and special forms with `symbol_is(v, "quote")` (interned only). Don't `strcmp` symbol bodies: that compares only print names. `missing` is a static uninterned symbol with key `missing\0builtin`.
- **Floats are never NaN** (#17 option B, #218). Every operation that could make one checks and panics instead (the arithmetic in builtins/intrinsics.c), and `make_float` asserts it in Debug builds. So `=` on floats is total and floats are ordinary dict keys and set members. `-0.0 = 0.0`, so they are one key and hash alike. `1` and `1.0` are not `=` (different types), so they are two keys. Infinities are allowed. A new float-producing operation must keep NaN out.
- **Strings** are length-tracked `UT_string`s and may contain NUL bytes. Every string operation works by length.

## Dicts and sets (champ.c, #31, #33)
- Persistent CHAMP tries: every update returns a new root sharing untouched nodes. There is no mutable dict, and no transient bulk construction yet.
- **Canonical form:** a non-root node always holds two or more entries; a removal that leaves a child with one entry inlines it into the parent. So a trie's shape depends only on its contents, and `champ_equal` is a parallel walk. Keep this invariant: `champ_validate` checks it, and the tests call it often.
- The trie takes each key's hash from its caller and rehashes stored keys only when pushing an entry down. `champ_set_hash_function` is a test hook for forcing collisions and deep paths.
- Empty tries are two statics (`champ_empty`), not GC objects.
- Iteration order follows the hash, so it is unspecified and differs between runs. Don't make small dicts keep insertion order by accident.

## Hashing
`hash.c` is the only file that knows the algorithm (streaming SipHash-1-3, tested against CPython's reference values); `value_hash.c` decides what each type feeds it: a type tag byte first, then the content (strings with a `0xFF` terminator, symbols by identity key, never by pointer; floats by their 64 bits, with `-0.0` hashed as `0.0`; dicts and sets as an order-independent sum). The key is random per process (`platform_random_bytes`), drawn on the first hash; `LYRA_HASH_SEED=<decimal>` fixes it for reproducible runs.

## Source positions (srcpos.c, #66)
- Every Value may carry where it was written: `Value.pos` (line and column packed into 32 bits, 0 = none) plus, in its GC header, a source name id and a macro expansion id. Both live in struct padding, so they cost nothing on 64-bit targets ([../gc/README.md](../gc/README.md), "Object layout"). `srcpos_of`/`srcpos_set` read and write all three; `srcpos_set` ignores the statics.
- **A position is never part of a value.** `values_equal`, hashing and `repr` must ignore it, so `(read "(a b)")` is `=` to `'(a b)` and prints the same. Don't make a new operation depend on it either.
- **Who stamps them:** the reader (every value, except the prelude's, which is read without positions so errors in it are reported at the user's call), quasiquote (each output list gets its template's position; inside a transformer, positioned template symbols are copied so they carry the expansion), macro expansion (lists and symbols in the expansion that have no position are replaced by copies carrying the call's, `srcpos_stamp_expansion`) and the macro expander's copies of code it changes, which keep the original's (`rebuild_append` in eval/body.c).
- **Stamp only values you just made.** An unpositioned value may be shared (a list held in a global, a symbol in a prelude macro's template), and stamping it in place would make every later use report this one's position. So the expansion fallback copies, and the other stampers only touch fresh allocations. Everything else makes values with no position, which is correct: the evaluator then keeps reporting the enclosing positioned form.
- **The expansion table** records each expansion of a positioned call (macro name, call position, enclosing expansion) and deduplicates identical records, so it grows with distinct call sites, not with evaluations: re-expanding the same code (`%eval` of one form in a loop) reuses the record. The name table (source paths, macro names) is deduplicated too. Neither holds GC pointers, and both live for the process.
- **Expansion chains are capped** at `SRCPOS_EXPANSION_DEPTH_MAX` (256) records (#288). A macro that expands into a call of itself (a loop macro) opens each expansion inside the last, so without the cap every iteration would be a new record, kept for the process. Past the cap, a new expansion's parent is a memoized copy of the chain without its outermost record, marked truncated, so a loop's chains repeat and deduplication finds them. Keep the cap above the 32 lines a panic prints, so those stay exact; only the count after them becomes a lower bound ("... and at least N more expansions"). The count comes from each record's `depth`, so formatting a panic never walks the whole chain. Anything new that makes records must go through `intern_expansion`, which keeps `depth` and the cap's invariants.
- Lines past 1,048,575 get no position, and columns past 4095 are stored as 4095.

## Decimal to double (decimal.c, #367)
- It rounds correctly for every input, by exact integer division, and so gives the same double on every platform and in every locale; `strtod` does neither (Windows' misrounds some ties). Don't trade that for speed without an exact fallback.
- It includes nothing from Lyra, because the compiler's runtime will share it. Keep it that way.
- `tests/exact_float.h` is its reference, by a different method (comparing decimal digits). Don't make one use the other.

## Printing (repr.c)
- `repr` is the **serializing** form, the one the REPL and panic messages use, and the inverse of `read` for ints, floats, booleans, strings, interned symbols and lists (tests/test_repr_props.c checks it). Keep that round trip. Dicts and sets come back from `read` as `(dict ...)`/`(set ...)` lists, since `read` doesn't evaluate; evaluating the text rebuilds them.
- An interned symbol prints bare if its name reads back as that symbol, and otherwise in the escaped form `@"..."` with string escapes (#93): reserved words (`true`, `nil`, `nan`, ...), the empty name, names with a delimiter, and names that would lex as a number, a quote prefix or a `<...>` value. `reader_symbol_name_is_bare` (reader/parser.c) decides, so the rule lives next to the lexer it mirrors: change both together.
- `nil` prints as `()`, the value it reads as.
- Floats are IEEE 754 binary64 (C `double`, #325). They print as the shortest decimal that reads back to the identical double (`shortest_digits` also tries the neighbours of `%.*e`'s nearest decimal, which a power of two needs). "Reads back" is asked of `decimal_to_double`, the conversion the reader uses: the two must stay the same function, or the round trip can break. The layout is JavaScript's (#325): positional for magnitudes from `1e-6` up to below `1e21`, always with a `.0` on whole numbers; exponent form outside that range, `1e21`, `1.5e-7`, `-5e-324`, with no `+` and no `.0`, since the exponent alone makes the reader produce a float. `inf` and `-inf` print as those words, which are the reader's literals for them. Floats are never NaN, but `repr_float` still prints one as `nan` (not the platform's `-nan(ind)`) should it slip through.
- Values with no readable form print as `<function>`, `<macro>`, `<intrinsic>`, `<intrinsic-macro>`, `<eval-env>`, with no address so output is stable (#103 Q10). The reader rejects `<` followed by a letter (reader/README.md), so this text never reads back as a symbol. Keep any new unreadable form in this `<word ...>` family.
- Uninterned symbols print as `<unique NAME SERIAL>`, e.g. `<unique G__0 3>` (#103 Q11), where SERIAL is the suffix of the identity key, so two with the same name look different. The serial counts uninterned symbols across the process, so it changes whenever anything (the prelude included) makes one more: tests compare such text with `without_serials` (tests/test_support.h). `missing`, whose suffix isn't a number, prints as `<unique missing>`.
- `string`, `print`, `write` and `panic` convert with `append_string_form` (builtins/intrinsics.c), which differs from `repr` only for a top-level string (unquoted) and a top-level symbol (bare name).
