# Process-level tests of the lyra executable: argument splitting, real argv
# contents, (exit) statuses, and panic statuses; also output, the REPL via
# stdin, UTF-8 arguments, diagnostics, stack overflow, `lyra doc`,
# docs/reference/ being up to date, module paths relative to the importing
# file, libraries in lib/ beside the entry file, and positions in module files.
# Run by ctest as
#   cmake -DLYRA=<path to lyra> -DLYRA_KEEPS_GOING=<path to lyra_keeps_going>
#         -DWORK=<scratch dir> [-DGC_STRESS=ON] -P cli_process_test.cmake
# GC_STRESS says lyra was built in GC stress mode (LYRA_GC_STRESS), where the
# deep-recursion cases below would take many minutes, so they are skipped.
# The unit-level argument tests live in tests/test_cli.c.

file(MAKE_DIRECTORY "${WORK}")
set(failures 0)

# run(<name> EXPECT_STATUS n [EXPECT_OUT text] [EXPECT_ERR_CONTAINS text]
#     [STDIN text] [AS_PROMPT] ARGS ...)
# Runs lyra with ARGS in ${WORK}. AS_PROMPT runs the build whose piped input
# goes on after an error, as the prompt does (CMakeLists.txt). Output is compared after stripping trailing
# whitespace (CRLF on Windows). A sanitizer report on stderr (a LYRA_SANITIZE
# build) fails the case whatever its status, since a report can follow an
# expected panic message and exit with the panic's own status. A ";" can't appear in ARGS or EXPECT_*: CMake
# splits lists at it, so the text arrives as separate arguments (#262).
function(run name)
    cmake_parse_arguments(R "AS_PROMPT" "EXPECT_STATUS;EXPECT_OUT;EXPECT_ERR_CONTAINS;STDIN" "ARGS" ${ARGN})
    # An empty value ("EXPECT_OUT \"\"") leaves the variable undefined, which
    # would silently skip the check; the keyword is listed as missing a value.
    if("EXPECT_OUT" IN_LIST R_KEYWORDS_MISSING_VALUES)
        set(R_EXPECT_OUT "")
    endif()
    set(program "${LYRA}")
    if(R_AS_PROMPT)
        set(program "${LYRA_KEEPS_GOING}")
    endif()
    set(input_args)
    if(DEFINED R_STDIN)
        file(WRITE "${WORK}/stdin.txt" "${R_STDIN}")
        set(input_args INPUT_FILE "${WORK}/stdin.txt")
    endif()
    execute_process(
        COMMAND "${program}" ${R_ARGS}
        WORKING_DIRECTORY "${WORK}"
        RESULT_VARIABLE status
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 300  # one that never ends fails: its status isn't a number
        ${input_args})
    string(STRIP "${out}" out)
    set(ok TRUE)
    if(NOT status EQUAL R_EXPECT_STATUS)
        set(ok FALSE)
        message("  status ${status}, expected ${R_EXPECT_STATUS}")
    endif()
    if(DEFINED R_EXPECT_OUT AND NOT out STREQUAL R_EXPECT_OUT)
        set(ok FALSE)
        message("  stdout [${out}], expected [${R_EXPECT_OUT}]")
    endif()
    if(DEFINED R_EXPECT_ERR_CONTAINS)
        string(FIND "${err}" "${R_EXPECT_ERR_CONTAINS}" pos)
        if(pos EQUAL -1)
            set(ok FALSE)
            message("  stderr [${err}] lacks [${R_EXPECT_ERR_CONTAINS}]")
        endif()
    endif()
    if(err MATCHES "runtime error: |ERROR: (Address|Leak)Sanitizer")
        set(ok FALSE)
        message("  stderr has a sanitizer report:\n${err}")
    endif()
    if(ok)
        message("ok: ${name}")
    else()
        message("FAIL: ${name}")
        math(EXPR n "${failures} + 1")
        set(failures ${n} PARENT_SCOPE)
    endif()
endfunction()

# ---- file and -c runs echo nothing (#172); only the REPL echoes values ----
run("-c: the last form's value is not printed" EXPECT_STATUS 0 EXPECT_OUT "3"
    ARGS -c "(print (repr (count \"abc\")))")
run("-c: a value-only program prints nothing" EXPECT_STATUS 0 EXPECT_OUT "" ARGS -c "(+ 1 2)")
run("-c: no form's value is printed, only explicit output" EXPECT_STATUS 0 EXPECT_OUT "a"
    ARGS -c "1 (print \"a\") 2")
file(WRITE "${WORK}/value.lyra" "(+ 1 2)\n\"s\"\n")
run("file: a value-only program prints nothing" EXPECT_STATUS 0 EXPECT_OUT "" ARGS value.lyra)
run("REPL: still echoes each value" EXPECT_STATUS 0 EXPECT_OUT "3
\"s\"" STDIN "(+ 1 2)\n\"s\"\n")

# ---- (exit) ----
run("exit with no argument is status 0" EXPECT_STATUS 0 EXPECT_OUT "" ARGS -c "(exit)")
run("exit with a code" EXPECT_STATUS 7 EXPECT_OUT "" ARGS -c "(exit 7)")
run("exit stops evaluation, keeps earlier output" EXPECT_STATUS 3 EXPECT_OUT "a"
    ARGS -c "(begin (write \"a\") (exit 3) (write \"b\"))")
run("exit with a status whose low 32 bits are 0 does not report success (#398)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "exit expects an exit status from" ARGS -c "(exit 4294967296)")
run("exit ends a file's run" EXPECT_STATUS 4 EXPECT_OUT "x" ARGS -c "(begin (write \"x\") (exit 4))")
run("exit with a non-int panics" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "exit expects an int exit status, but got \"1\""
    ARGS -c "(exit \"1\")")

# ---- panics keep their statuses ----
run("panic exits 1" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "panic: boom" ARGS -c "(panic \"boom\")")
run("panic-with-status exits with its status" EXPECT_STATUS 3 EXPECT_ERR_CONTAINS "panic: bad"
    ARGS -c "(panic-with-status 3 \"bad\")")

# ---- command-line-args ----
run("-c: index 0 is -c" EXPECT_STATUS 0 EXPECT_OUT "(\"-c\")" ARGS -c "(print (repr (command-line-args)))")
run("-c: program args follow, flags included" EXPECT_STATUS 0 EXPECT_OUT "(\"-c\" \"x\" \"-h\" \"--\")"
    ARGS -c "(print (repr (command-line-args)))" x -h --)

file(WRITE "${WORK}/script.lyra" "(print (repr (command-line-args)))\n")
run("file: path then args" EXPECT_STATUS 0 EXPECT_OUT "(\"script.lyra\" \"a\" \"b c\")"
    ARGS script.lyra a "b c")
run("file: flags after the file belong to the program" EXPECT_STATUS 0
    EXPECT_OUT "(\"script.lyra\" \"-c\" \"-h\")" ARGS script.lyra -c -h)

file(WRITE "${WORK}/-weird.lyra" "(print (repr (command-line-args)))\n")
run("-- allows a file starting with a dash" EXPECT_STATUS 0 EXPECT_OUT "(\"-weird.lyra\" \"a\")"
    ARGS -- -weird.lyra a)
run("a dashed file without -- is an unknown option" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "unknown option"
    ARGS -weird.lyra)
run("-c without code is an error" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "-c requires code" ARGS -c)

run("REPL: command-line-args is the empty string" EXPECT_STATUS 0 EXPECT_OUT "(\"\")"
    STDIN "(command-line-args)\n")
run("REPL: exit ends the session with its status" EXPECT_STATUS 5 STDIN "(exit 5)\n(write \"unreachable\")\n")
# The status proves the session kept going (and kept `ten`) after the panic.
# Cheap enough to run under GC stress, unlike the stack overflow case below.
run("REPL: survives a panic" AS_PROMPT EXPECT_STATUS 10 EXPECT_ERR_CONTAINS "panic: boom"
    STDIN "(fn ten () 10)\n(panic \"boom\")\n(exit (ten))\n")

# ---- REPL multi-line input (#105) ----
# Piped stdin; there are no prompts when stdin is not a terminal, so the
# continuation prompt itself and Ctrl-C (a TTY-only keypress) are not
# reachable here.
run("REPL: a form across several lines evaluates once" EXPECT_STATUS 0 EXPECT_OUT "3"
    STDIN "(+ 1
   2
)
")
run("REPL: indented body lines and blank lines inside a form" EXPECT_STATUS 0 EXPECT_OUT "<function>
6"
    STDIN "(fn f (x)

    (* x 2))
(f 3)
")
run("REPL: an open form after complete ones evaluates all its forms once complete" EXPECT_STATUS 0 EXPECT_OUT "a()
b()"
    STDIN "(write \"a\") (write \"b\"
)
")
run("REPL: a string literal can't span lines (#149)" AS_PROMPT EXPECT_STATUS 0 EXPECT_OUT "\"ok\""
    EXPECT_ERR_CONTAINS "<stdin>:1:1: syntax error: unterminated string literal" STDIN "\"a
\"ok\"
")
run("REPL: a literal with an escaped newline still works" EXPECT_STATUS 0 EXPECT_OUT "\"a\\nb\""
    STDIN "\"a\\nb\"\n")
run("-c: a backslash before a raw newline is the same error, on the right line (#149)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:8: syntax error: line break inside a string literal"
    ARGS -c "(print \"a\\
b\")")
run("-c: a raw newline in a string literal names the line and suggests \\n (#149)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:8: syntax error: line break inside a string literal
    (print \"a
           ^^
  hint: write `\\n` for a newline in a string"
    ARGS -c "(print \"a
b\")")
run("REPL: a stray ) is reported at once" AS_PROMPT EXPECT_STATUS 0 EXPECT_OUT "3"
    EXPECT_ERR_CONTAINS "<stdin>:1:1: syntax error: unmatched `)`" STDIN ")
(+ 1 2)
")
run("REPL: an error inside an open entry is reported without waiting" AS_PROMPT EXPECT_STATUS 9
    EXPECT_ERR_CONTAINS "<stdin>:2:2: syntax error: unknown escape sequence" STDIN "(quote 1
\"\\q\"
(exit 9)
")
run("REPL: end of input mid-entry reports the unclosed form" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "<stdin>:1:1: syntax error: unclosed `(`" STDIN "(+ 1
2
")
run("REPL: an unfinished entry is a parse error, not evaluated" EXPECT_STATUS 1 EXPECT_OUT "x()"
    EXPECT_ERR_CONTAINS "<stdin>:2:1: syntax error: unclosed `(`"
    STDIN "(write \"x\")
(list
")
run("REPL: a last line without a line break is run (#452)" EXPECT_STATUS 0 EXPECT_OUT "1
()
2
()"
    STDIN "(print 1)\n(print 2)")
run("REPL: an unfinished last line without a line break is a syntax error (#452)" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "<stdin>:1:1: syntax error: unclosed `(`" STDIN "(print 1")
run("piped: a panic stops there and fails (#456)" EXPECT_STATUS 1 EXPECT_OUT "1
()
2
()"
    EXPECT_ERR_CONTAINS "<stdin>:2:11: panic: boom"
    STDIN "(print 1)\n(print 2) (panic \"boom\") (print 3)\n(print 4)\n(exit 9)\n")
run("piped: panic-with-status gives its status, as in a file" EXPECT_STATUS 3 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "panic: bad" STDIN "(panic-with-status 3 \"bad\")\n(print 4)\n")
run("piped: a syntax error stops there and fails" EXPECT_STATUS 1 EXPECT_OUT "1
()"
    EXPECT_ERR_CONTAINS "<stdin>:2:1: syntax error: unmatched `)`" STDIN "(print 1)\n)\n(print 4)\n(exit 9)\n")
run("piped: a syntax error inside an open entry stops there" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "<stdin>:2:1: syntax error: unterminated" STDIN "(print 1\n\"a\n)\n(exit 9)\n")
run("piped: a bad import stops there" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "nowhere.lyra" STDIN "(print \"before\") (import \"nowhere.lyra\" (x))\n(exit 9)\n")

# Non-ASCII arguments reach the program as UTF-8 (count is in bytes).
file(WRITE "${WORK}/utf8.lyra" "(print (repr (count (car (cdr (command-line-args))))))\n")
run("file args are UTF-8" EXPECT_STATUS 0 EXPECT_OUT "6" ARGS utf8.lyra "héllo")
run("-c code is UTF-8" EXPECT_STATUS 0 EXPECT_OUT "6" ARGS -c "(print (repr (count \"héllo\")))")

# ---- source is read with its length, not as a C string (#75) ----
run("-c: a trailing comment is not a parse error" EXPECT_STATUS 0 EXPECT_OUT "3" ARGS -c "(print (repr (+ 1 2))) # done")
file(WRITE "${WORK}/comment.lyra" "(print (repr (+ 1 2)))\n# trailing comment")
run("file: a trailing comment is not a parse error" EXPECT_STATUS 0 EXPECT_OUT "3" ARGS comment.lyra)

# ---- comments are #, and ; is an error (#103) ----
# A `;` can't go in ARGS or EXPECT_* (CMake splits lists at it), so the
# sources with one are files and the expected texts stop short of it.
file(WRITE "${WORK}/hash.lyra" "# a whole-line comment\n(print (repr (quote (1# straight after a number\n  2 # inside a list\n  a#b c\n))))\n")
run("file: # comments in every position" EXPECT_STATUS 0 EXPECT_OUT "(1 2 a)" ARGS hash.lyra)
file(WRITE "${WORK}/semicolon.lyra" "(print 1)\n(+ 1 2) ; an old-style comment\n(print 2)\n")
run("file: ; is a syntax error that points to #, and nothing runs" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "  hint: Lyra comments start with `#`"
    ARGS semicolon.lyra)
run("-c: nan is a syntax error, since Lyra has no NaN (#93)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:9: syntax error: `nan` is not a value"
    ARGS -c "(list 1 nan)")
run("-c: ** is reserved, and the error suggests one star (#295)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:12: syntax error: `**` is reserved
    (lambda (a **opts) a)
               ^^^^^^
  hint: write a rest parameter or a spread with one star, as `*opts`"
    ARGS -c "(lambda (a **opts) a)")
run("-c: a bare ** suggests *rest (#295)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:2: syntax error: `**` is reserved
    (**)
     ^^
  hint: write a rest parameter or a spread with one star, as `*rest`"
    ARGS -c "(**)")
run("-c: *xs spreads a list into a call (#295)" EXPECT_STATUS 0
    EXPECT_OUT "(1 2 3 4 5 6)"
    ARGS -c "(define xs (list 1 2 3)) (print (list *xs 4 5 6))")
run("-c: binding a literal names it (#93)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "panic: `true` is a literal and can't be bound"
    ARGS -c "(define true 5)")
run("-c: an escaped symbol prints escaped (#93)" EXPECT_STATUS 0
    EXPECT_OUT "(@\"true\" @\"a b\" true)"
    ARGS -c "(print (repr (list (symbol \"true\") '@\"a b\" true)))")
run("-c: a printed function can't be read back" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:7: syntax error: `<function>` is a printed value that can't be read back"
    ARGS -c "(list <function> 1)")
# A long <letter token is cut to 37 bytes plus "...", and never inside a UTF-8
# sequence: in the second, the cut would split the é, so it backs off to 36.
string(REPEAT "a" 59 a59)
string(REPEAT "a" 36 a36)
string(REPEAT "a" 35 a35)
run("-c: a long <letter token is cut in the message" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "syntax error: `<${a36}...` is a printed value" ARGS -c "<${a59}")
run("-c: the cut doesn't split a UTF-8 character" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "syntax error: `<${a35}...` is a printed value" ARGS -c "<${a35}é${a36}")
run("REPL: an unreadable value echoes in <...> form" EXPECT_STATUS 0 EXPECT_OUT "<intrinsic>
<unique missing>"
    STDIN "car\nmissing\n")
run("-c: < and <= are still symbols" EXPECT_STATUS 0 EXPECT_OUT "true true"
    ARGS -c "(print (< 1 2) \" \" (<= 2 2))")
# CMake strings can't hold a NUL, so lyra writes the file itself (\0 escape).
run("write a source file containing a NUL" EXPECT_STATUS 0
    ARGS -c "(write-file \"nul.lyra\" \"(write \\\"a\\\")\\n(write \\\"b\\\") \\0 (write \\\"c\\\")\")")
run("file: a NUL in source is a syntax error with its position, and nothing runs" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "nul.lyra:2:13: syntax error: NUL byte outside a string literal" ARGS nul.lyra)

# ---- unbalanced parens say where to look (#101) ----
file(WRITE "${WORK}/swallowed.lyra"
    "(fn f (x)\n  (let (y 1)\n    (+ x y))\n\n(fn g (x)\n  (* x 2))\n\n(g 3)\n")
run("file: a dropped ) is located by the next column-1 form" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "swallowed.lyra:1:1: syntax error: unclosed `(`: still open at line 5, which starts a new form at column 1
    (fn f (x)
    ^
  hint: it probably needs a `)` before line 5"
    ARGS swallowed.lyra)
file(WRITE "${WORK}/swallowed2.lyra" "(fn f (x)\n  (let (y 1)\n    (+ x y)\n(fn g (x) x)\n")
run("file: the innermost open list is named, with the count" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "(2 lists are unclosed)" ARGS swallowed2.lyra)
file(WRITE "${WORK}/unclosed.lyra" "(write \"a\")\n(fn sum-checks (xs)\n  (if (empty? xs)\n      0\n      (+ (car xs) (sum-checks (cdr xs)))\n")
run("file: an unclosed ( at EOF names the innermost open list, and nothing runs" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "unclosed.lyra:3:3: syntax error: unclosed `(`: still open at the end of the input (2 lists are unclosed)"
    ARGS unclosed.lyra)
file(WRITE "${WORK}/unclosed-string.lyra" "(list \"a\n(b\" 1\n")
run("file: a line break inside a string is the error, not the open (list (#149)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "unclosed-string.lyra:1:7: syntax error: line break inside a string literal"
    ARGS unclosed-string.lyra)
run("-c: an unclosed ( names its opener" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:9: syntax error: unclosed `(`: still open at the end of the input"
    ARGS -c "(+ 1 2) (+ 3")
run("-c: an extra ) is reported where it is" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:8: syntax error: unmatched `)`: there is no open `(` for it to close"
    ARGS -c "(+ 1 2))")
run("-c: a quote before ) has no expression" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:9: syntax error: `'` has no expression after it"
    ARGS -c "(list 1 ')")
run("-c: a malformed number names its position and why (#175)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:7: syntax error: malformed number literal `0x`"
    ARGS -c "(list 0x)")
run("-c: a leading zero explains itself (#175)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:7: syntax error: malformed number literal `017`
    (list 017)
          ^^^
  hint: leading zeros are not allowed in decimal integers"
    ARGS -c "(list 017)")
run("-c: a leading zero on a non-octal literal does not suggest octal (#175)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:7: syntax error: malformed number literal `08`
    (list 08)
          ^^
  hint: leading zeros are not allowed in decimal integers (write `8`)"
    ARGS -c "(list 08)")
run("-c: an out-of-range int names its position and the range (#175)" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:7: syntax error: integer literal 0xFFFFFFFFFFFFFFFF is out of range for int, which holds -9223372036854775808 to 9223372036854775807"
    ARGS -c "(list 0xFFFFFFFFFFFFFFFF)")

# ---- stack overflow (#54) ----
# Under GC stress every allocation marks the whole heap, which grows with the
# recursion depth, so these cost quadratic time (3000 deep alone takes most of a
# minute). They test stack size and the overflow panic, not rooting, and the
# normal build runs them; the parser nesting cases below allocate nothing and
# stay.
if(GC_STRESS)
    message("skip: stack overflow and stack size cases (GC stress build)")
else()
    run("deep recursion is a panic, after earlier output" EXPECT_STATUS 1 EXPECT_OUT "before"
        EXPECT_ERR_CONTAINS "panic: stack overflow: recursion too deep"
        ARGS -c "(write \"before\") (fn deep (n) (if (= n 0) 0 (+ 1 (deep (- n 1))))) (deep 1000000)")
    # Macro expansion that never ends and nests ever deeper (#369) stops at its
    # own limit, before the stack runs out. (That it is `m` at 2:1 also shows
    # the innermost call the program wrote is the one reported.)
    foreach(template "(lambda () (m))" "(lambda () (m) (m))" "(let ((y 1)) (m))" "(let ((y (m))) y)"
            "(match 1 (y (m)))" "(match (m) (y y))" "(if true (begin 1 (m)) 2)" "(list (m) (m))" "(dict (1 (m)))"
            "(begin 1 (m))")
        file(WRITE "${WORK}/endless.lyra" "(define-macro m (lambda () `${template}))\n(m)\n")
        run("file: a macro that expands to ${template} stops at the depth limit" EXPECT_STATUS 1
            EXPECT_ERR_CONTAINS "endless.lyra:2:1: panic: `m` is still expanding after 1024 levels
    (m)
    ^^^
  hint: a macro that calls itself must stop by testing its arguments, because it expands before the code runs
" ARGS endless.lyra)
    endforeach()
    # `m` comes back by way of `fn` or `my-when`, which must not be blamed,
    # whichever of the two is the one past the limit.
    foreach(template "(fn g () (m))" "(my-when true (m))")
        foreach(call "(lambda () (m))" "(fn ff () (m))")
            file(WRITE "${WORK}/endless.lyra" "(define-macro my-when (lambda (c x) `(if ,c ,x nil)))\n(define-macro m (lambda () `${template}))\n${call}\n")
            string(FIND "${call}" "(m)" column)
            math(EXPR column "${column} + 1")
            run("file: ${call} blames `m`, which expands to ${template}" EXPECT_STATUS 1
                EXPECT_ERR_CONTAINS "endless.lyra:3:${column}: panic: `m` is still expanding after 1024 levels
    ${call}
" ARGS endless.lyra)
        endforeach()
    endforeach()
    # The status proves the session kept going (and kept `deep`) after the panic.
    run("piped: a stack overflow stops there" EXPECT_STATUS 1 EXPECT_ERR_CONTAINS "panic: stack overflow"
        STDIN "(fn deep (n) (if (= n 0) 0 (+ 1 (deep (- n 1)))))\n(deep 1000000)\n(exit 9)\n")
    run("REPL: survives a stack overflow" AS_PROMPT EXPECT_STATUS 10
        EXPECT_ERR_CONTAINS "panic: stack overflow: recursion too deep"
        STDIN "(fn deep (n) (if (= n 0) 0 (+ 1 (deep (- n 1)))))\n(deep 1000000)\n(exit (deep 10))\n")
    # The executable has an 8 MiB stack on every platform (#119: the Windows default
    # is 1 MiB, where 800-deep non-tail nesting panicked). The second case recurses
    # 3000 non-tail calls deep. The first, foldr over 10000 elements, also used to
    # overflow there; foldr is constant-stack now (#278), so it is a regression
    # check for that, not a measure of stack depth.
    run("stack: foldr over 10000 elements" EXPECT_STATUS 0 EXPECT_OUT "50005000"
        ARGS -c "(fn build (n acc) (if (= n 0) acc (build (- n 1) (cons n acc)))) (write (repr (foldr (build 10000 nil) + 0)))")
    run("stack: 3000 deep non-tail recursion" EXPECT_STATUS 0 EXPECT_OUT "3000"
        ARGS -c "(fn deep (n) (if (= n 0) 0 (+ 1 (deep (- n 1))))) (write (repr (deep 3000)))")
endif()
# Source nested deeper than the stack allows is a parse error, not a crash.
string(REPEAT "(" 1000000 deep_open)
string(REPEAT ")" 1000000 deep_close)
file(WRITE "${WORK}/deep.lyra" "(write \"a\")\n${deep_open}1${deep_close}\n")
run("file: nesting too deep is a parse error, and nothing runs" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "parse error: nesting too deep" ARGS deep.lyra)
# The 1000000-level cases above don't depend on the stack size: that many
# levels need more than 8 MiB even for the smallest frames (Release builds
# included, which is where 30000 levels stopped being enough, #131).
# A command-line argument, though, is limited to 32767 characters on Windows
# (128 KiB on Linux, so 130000 there), so the -c case is left unclosed: the
# guard trips long before the parser would reach the end of input. On Windows
# 30000 levels exhaust the stack only in builds with large frames (Debug), so
# probe with the same depth in a file first and skip the -c case (the skip shows under
# ctest -V) when the parser instead reaches the end of input and reports the
# unclosed parens; any other outcome fails.
set(deep_arg_works TRUE)
if(WIN32)
    string(REPEAT "(" 30000 deep_arg)
    file(WRITE "${WORK}/deep-arg.lyra" "${deep_arg}")
    execute_process(COMMAND "${LYRA}" deep-arg.lyra WORKING_DIRECTORY "${WORK}"
                    ERROR_VARIABLE probe_err OUTPUT_QUIET)
    string(FIND "${probe_err}" "parse error: nesting too deep" probe_pos)
    if(probe_pos EQUAL -1)
        set(deep_arg_works FALSE)
        string(FIND "${probe_err}" "syntax error: unclosed `(`" unclosed_pos)
        if(unclosed_pos EQUAL -1)
            message("FAIL: -c nesting probe: neither a nesting nor an unclosed-paren error [${probe_err}]")
            math(EXPR failures "${failures} + 1")
        endif()
    endif()
else()
    string(REPEAT "(" 130000 deep_arg)
endif()
if(deep_arg_works)
    run("-c: nesting too deep is a parse error" EXPECT_STATUS 1
        EXPECT_ERR_CONTAINS "parse error: nesting too deep" ARGS -c "${deep_arg}")
else()
    message("skip: -c: nesting too deep is a parse error (a 32767-character argument does not "
            "exhaust the stack in this build; the file and REPL cases cover the guard)")
endif()
# The status proves the REPL read the next line after the parse failure.
run("REPL: nesting too deep is a parse error, then the session goes on" AS_PROMPT EXPECT_STATUS 9
    EXPECT_OUT "" EXPECT_ERR_CONTAINS "parse error: nesting too deep"
    STDIN "${deep_open}1${deep_close}\n(exit 9)\n")
# Spread over lines, the entry must fail at the guard, not be read on as
# "still open": a lone "(" on line 1 (incomplete), then the deep line.
run("REPL: a deeply nested multi-line entry hits the nesting error at once" AS_PROMPT EXPECT_STATUS 9
    EXPECT_OUT "" EXPECT_ERR_CONTAINS "parse error: nesting too deep"
    STDIN "(\n${deep_open}\n(exit 9)\n")

run("piped: nesting too deep stops there" EXPECT_STATUS 1
    EXPECT_OUT "" EXPECT_ERR_CONTAINS "parse error: nesting too deep"
    STDIN "${deep_open}1${deep_close}\n(exit 9)\n")

# ---- lyra doc ----
run("doc NAME shows kind and parameter list" EXPECT_STATUS 0
    ARGS doc foldl)
execute_process(COMMAND "${LYRA}" doc foldl OUTPUT_VARIABLE doc_out)
string(FIND "${doc_out}" "foldl: function\n  (foldl lst f acc)\n" pos)
if(pos EQUAL -1)
    message("FAIL: doc foldl output [${doc_out}]")
    math(EXPR failures "${failures} + 1")
endif()
run("doc of an unknown name fails with suggestions" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "Did you mean: contains" ARGS doc contains?)
run("doc with no name is a usage error" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "usage: lyra doc NAME" ARGS doc)
run("doc --all lists everything" EXPECT_STATUS 0 ARGS doc --all)
run("(doc name) in the REPL" EXPECT_STATUS 0 STDIN "(doc car)\n"
    ARGS)
file(WRITE "${WORK}/doc" "(print (repr (+ 1 2)))\n")
run("a script named doc runs after --" EXPECT_STATUS 0 EXPECT_OUT "3" ARGS -- doc)

# The committed reference (docs/reference/) must match what the docs in
# src/doc/doc_builtins.c generate. If this fails, regenerate it:
#     lyra doc --markdown docs/reference
set(reference "${CMAKE_CURRENT_LIST_DIR}/../docs/reference")
file(REMOVE_RECURSE "${WORK}/reference")
file(MAKE_DIRECTORY "${WORK}/reference")
run("doc --markdown writes the reference" EXPECT_STATUS 0 ARGS doc --markdown reference)
# A directory that doesn't exist is reported once, not once per page.
execute_process(COMMAND "${LYRA}" doc --markdown no-such-dir/nested
    WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE missing_status ERROR_VARIABLE missing_err)
string(REGEX MATCHALL "Error: " missing_errors "${missing_err}")
list(LENGTH missing_errors missing_error_count)
if(missing_status EQUAL 0 OR NOT missing_error_count EQUAL 1)
    message("FAIL: doc --markdown into a missing directory: status ${missing_status}, "
            "${missing_error_count} errors (want non-zero and 1): ${missing_err}")
    math(EXPR failures "${failures} + 1")
else()
    message("ok: doc --markdown into a missing directory reports one error")
endif()
file(GLOB generated RELATIVE "${WORK}/reference" "${WORK}/reference/*")
file(GLOB committed RELATIVE "${reference}" "${reference}/*")
list(SORT generated)
list(SORT committed)
if(NOT generated STREQUAL committed)
    message("FAIL: docs/reference has [${committed}] but lyra generates [${generated}]; "
            "regenerate with: lyra doc --markdown docs/reference")
    math(EXPR failures "${failures} + 1")
else()
    set(stale "")
    foreach(f ${generated})
        execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files --ignore-eol
                        "${WORK}/reference/${f}" "${reference}/${f}" RESULT_VARIABLE differs)
        if(NOT differs EQUAL 0)
            list(APPEND stale "${f}")
        endif()
    endforeach()
    if(stale)
        message("FAIL: docs/reference is out of date (${stale}); "
                "regenerate with: lyra doc --markdown docs/reference")
        math(EXPR failures "${failures} + 1")
    else()
        message("ok: docs/reference is up to date")
    endif()
endif()

# ---- a leading UTF-8 ﻿ in a source file is skipped (#180) ----
file(WRITE "${WORK}/bom.lyra" "﻿(print \"bom ok\")\n")
file(WRITE "${WORK}/bom-mid.lyra" "(print \"a\")\n﻿(print \"b\")\n")
file(WRITE "${WORK}/bom-bad.lyra" "﻿)\n")
file(MAKE_DIRECTORY "${WORK}/bommod")
file(WRITE "${WORK}/bommod/m.lyra" "﻿(export bom-val) (define bom-val 42)\n")
file(WRITE "${WORK}/bom-import.lyra" "﻿(import \"bommod/m.lyra\" (bom-val))\n(print (repr bom-val))\n")
file(WRITE "${WORK}/bom-load.lyra" "(%eval-string (load-file \"bom.lyra\"))\n(print (repr (> (count (read-file \"bom.lyra\")) (count (load-file \"bom.lyra\")))))\n")
run("file: a leading BOM is skipped" EXPECT_STATUS 0 EXPECT_OUT "bom ok" ARGS bom.lyra)
run("file: positions do not count the BOM" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "bom-bad.lyra:1:1: syntax error: unmatched `)`" ARGS bom-bad.lyra)
run("file: an imported module may start with a BOM" EXPECT_STATUS 0 EXPECT_OUT "42" ARGS bom-import.lyra)
run("file: load-file skips a BOM, read-file keeps it" EXPECT_STATUS 0 EXPECT_OUT "bom ok
true" ARGS bom-load.lyra)
run("file: a BOM in the middle is not stripped" EXPECT_STATUS 1 EXPECT_OUT "a"
    EXPECT_ERR_CONTAINS "undefined variable" ARGS bom-mid.lyra)
run("-c: a leading BOM is not stripped" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "undefined variable" ARGS -c "﻿(print 1)")
# `read` yields the symbol, so compare it with `'x`: a stripped BOM would make both lines `true`.
file(WRITE "${WORK}/bom-read.lyra" "(print (repr (= (read \"x\") 'x)))\n(print (repr (= (read \"﻿x\") 'x)))\n")
run("read: a BOM in the string is not stripped" EXPECT_STATUS 0 EXPECT_OUT "true
false" ARGS bom-read.lyra)

# ---- a CR-only file reports positions by line (#179) ----
file(WRITE "${WORK}/cr-only.lyra" "(print 1)\r# a comment\r)\r")
run("file: a CR-only file counts lines in an error position" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "cr-only.lyra:3:1: syntax error: unmatched `)`" ARGS cr-only.lyra)

# ---- panics say where they happened (#66) ----
file(WRITE "${WORK}/pos-macro.lyra" "(define-macro add-one (lambda (x)\n  `(+ ,x one)))\n\n(define-macro twice (lambda (x)\n  `(begin (add-one ,x) (add-one ,x))))\n\n(twice 5)\n")
run("file: a panic in a macro expansion names the template and the calls" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "pos-macro.lyra:2:10: panic: undefined variable: `one`
    `(+ ,x one)))
           ^^^
  in expansion of `add-one` at pos-macro.lyra:5:11
  in expansion of `twice` at pos-macro.lyra:7:1" ARGS pos-macro.lyra)
run("-c: a panic location says <command>" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:2:3: panic: car expects a list, but got 5" ARGS -c "(print 1)\n  (car 5)")
run("REPL: piped lines are counted through" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<stdin>:2:5: panic: car expects a list, but got 5" STDIN "(print 1)\n1 2 (car 5)\n")
file(MAKE_DIRECTORY "${WORK}/posmod")
file(WRITE "${WORK}/posmod/m.lyra" "(export bad)\n  (define bad (lambda (x)\n    (car x)))\n")
file(WRITE "${WORK}/pos-import.lyra" "(import \"posmod/m.lyra\" (bad))\n(bad 5)\n")
run("file: a panic in an imported module names the module file" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "posmod/m.lyra:3:5: panic: car expects a list, but got 5" ARGS pos-import.lyra)
# ---- modules are files, resolved from the importing file (#122) ----
file(MAKE_DIRECTORY "${WORK}/modapp/util")
file(MAKE_DIRECTORY "${WORK}/modapp/lib")
file(WRITE "${WORK}/modapp/util/text.lyra" "(import \"../lib/shout.lyra\" (shout))\n(export greet)\n(define greet (lambda (n) (shout (string \"hello \" n))))\n")
file(WRITE "${WORK}/modapp/lib/shout.lyra" "(export shout)\n(define shout (lambda (s) (string s \"!\")))\n")
file(WRITE "${WORK}/modapp/lib/answer.lyra" "(export answer)\n(define answer 42)\n")
file(WRITE "${WORK}/modapp/main.lyra" "(import \"util/text.lyra\" (greet))\n(import answer (answer))\n(print (greet \"you\") answer)\n")
run("file: imports are relative to the importing file, libraries to lib/ beside the entry file" EXPECT_STATUS 0
    EXPECT_OUT "hello you!42" ARGS modapp/main.lyra)
file(WRITE "${WORK}/modapp/top.lyra" "(export x)\n(define x 1)\n\n  (print x)\n")
file(WRITE "${WORK}/modapp/use-top.lyra" "(import \"top.lyra\" (x))\n")
run("file: a module's non-definition is reported at its position" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "modapp/top.lyra:4:3: panic: a module may contain only definitions (`define`, `define-macro`, `fn`, `type`, `export`, `import`) at its top level, but got (print x)" ARGS modapp/use-top.lyra)
file(WRITE "${WORK}/modapp/cyc-main.lyra" "(import \"cyc-mod.lyra\" (m))\n")
file(WRITE "${WORK}/modapp/cyc-mod.lyra" "(import \"cyc-main.lyra\" (z))\n(export m)\n(define m 1)\n")
run("file: importing the entry file back is a cycle" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "panic: import: files can't import each other in a cycle: \"modapp/cyc-main.lyra\" -> \"modapp/cyc-mod.lyra\" -> \"modapp/cyc-main.lyra\"" ARGS modapp/cyc-main.lyra)
# ---- a file's content decides its kind: module or script (#122, Q20 (d)) ----
file(MAKE_DIRECTORY "${WORK}/kinds")
file(WRITE "${WORK}/kinds/with-main.lyra" "(export twice)\n(define twice (lambda (x) (* 2 x)))\n(fn main () (begin (print \"main ran: \" (twice 21)) 99))\n")
run("file: running a module calls its main with no arguments; its value is ignored" EXPECT_STATUS 0
    EXPECT_OUT "main ran: 42" ARGS kinds/with-main.lyra)
file(WRITE "${WORK}/kinds/no-main.lyra" "(export x)\n(define x (begin (print \"initializer\") 1))\n")
run("file: running a module without main just loads it" EXPECT_STATUS 0 EXPECT_OUT "initializer" ARGS kinds/no-main.lyra)
file(WRITE "${WORK}/kinds/main-panics.lyra" "(define main (lambda () (car 5)))\n")
run("file: a panic in main exits as any panic" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "panic: car expects a list, but got 5" ARGS kinds/main-panics.lyra)
file(WRITE "${WORK}/kinds/main-args.lyra" "(fn main (x) x)\n")
run("file: main is called with no arguments" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "panic: `main` is called without arguments, but it expects 1" ARGS kinds/main-args.lyra)
file(WRITE "${WORK}/kinds/main-value.lyra" "(define main 5)\n")
run("file: a main that isn't a function is an error" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "panic: `main` must be a function, but it is 5" ARGS kinds/main-value.lyra)
file(WRITE "${WORK}/kinds/script.lyra" "(fn main () (print \"main ran\"))\n(print \"script ran\")\n")
run("file: a script runs top to bottom and its main is not called" EXPECT_STATUS 0
    EXPECT_OUT "script ran" ARGS kinds/script.lyra)
file(WRITE "${WORK}/kinds/export-then-code.lyra" "(export f)\n(define f 1)\n\n(print \"should not run\")\n")
run("file: a file that exports and has a non-definition is an error, before the code runs" EXPECT_STATUS 1
    EXPECT_OUT "" EXPECT_ERR_CONTAINS "kinds/export-then-code.lyra:4:1: panic: export: a file that exports names is a module, which may contain only definitions, but got (print \"should not run\")" ARGS kinds/export-then-code.lyra)
file(WRITE "${WORK}/kinds/code-then-export.lyra" "(print \"ran first\")\n(define f 1)\n(export f)\n")
run("file: a non-definition before export is the same error" EXPECT_STATUS 1
    EXPECT_OUT "ran first" EXPECT_ERR_CONTAINS "kinds/code-then-export.lyra:1:1: panic: export: a file that exports names is a module, which may contain only definitions, but got (print \"ran first\")" ARGS kinds/code-then-export.lyra)
run("-c: export does nothing alongside other code" EXPECT_STATUS 0 EXPECT_OUT "ok" ARGS -c "(export x) (print \"ok\")")
run("REPL: export does nothing alongside other code" EXPECT_STATUS 0 EXPECT_OUT "()\nok\n()" STDIN "(export x)\n(print \"ok\")\n")
file(WRITE "${WORK}/kinds/macro-script.lyra" "(define-macro show (lambda (x) `(print ,x)))\n(show \"expression ran\")\n(fn main () (print \"main ran\"))\n")
run("file: a macro that expands to an expression makes the file a script" EXPECT_STATUS 0
    EXPECT_OUT "expression ran" ARGS kinds/macro-script.lyra)
file(WRITE "${WORK}/kinds/import-script.lyra" "(import \"macro-script.lyra\" (main))\n")
run("file: importing a script is an error" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "panic: a module may contain only definitions (`define`, `define-macro`, `fn`, `type`, `export`, `import`) at its top level, but got (print \"expression ran\")" ARGS kinds/import-script.lyra)
file(WRITE "${WORK}/kinds/macro-defs.lyra" "(define-macro defs (lambda (a b) `(begin (define ,a 1) (define ,b 2))))\n(defs p q)\n(fn main () (print (+ p q)))\n")
run("file: a macro that expands to definitions keeps the file a module" EXPECT_STATUS 0
    EXPECT_OUT "3" ARGS kinds/macro-defs.lyra)
# Every unit (a file, a -c string, a REPL entry) resolves its literal
# imports before anything else runs (#122 Q25): a module run directly and the
# same module imported see the same thing, and a bad import fails before any
# of the unit's effects.
file(WRITE "${WORK}/kinds/hoist-lib.lyra" "(export double)\n(define double (lambda (x) (* 2 x)))\n(define secret 1)\n")
file(WRITE "${WORK}/kinds/hoist.lyra" "(export answer)\n(define answer (double 21))\n(import \"hoist-lib.lyra\" (double))\n(fn main () (print \"answer: \" answer))\n")
run("hoist: a module run directly sees an import written below its use" EXPECT_STATUS 0
    EXPECT_OUT "answer: 42" ARGS kinds/hoist.lyra)
file(WRITE "${WORK}/kinds/hoist-user.lyra" "(import \"hoist.lyra\" (answer))\n(print \"imported: \" answer)\n")
run("hoist: the same module imported sees it too" EXPECT_STATUS 0
    EXPECT_OUT "imported: 42" ARGS kinds/hoist-user.lyra)
file(WRITE "${WORK}/kinds/hoist-script.lyra" "(print \"script: \" (double 4))\n(import \"hoist-lib.lyra\" (double))\n")
run("hoist: a script's imports come first too" EXPECT_STATUS 0
    EXPECT_OUT "script: 8" ARGS kinds/hoist-script.lyra)
file(WRITE "${WORK}/kinds/before-missing.lyra" "(print \"before\")\n(import \"nowhere.lyra\" (x))\n")
run("hoist: a missing module fails before the script prints" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "nowhere.lyra" ARGS kinds/before-missing.lyra)
file(WRITE "${WORK}/kinds/before-cycle.lyra" "(print \"before\")\n(import \"cycle-back.lyra\" (y))\n")
file(WRITE "${WORK}/kinds/cycle-back.lyra" "(export y)\n(import \"before-cycle.lyra\" (z))\n(define y 1)\n")
run("hoist: an import cycle fails before the script prints" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "panic: import: files can't import each other in a cycle: \"kinds/before-cycle.lyra\" -> \"kinds/cycle-back.lyra\" -> \"kinds/before-cycle.lyra\"" ARGS kinds/before-cycle.lyra)
file(WRITE "${WORK}/kinds/before-unexported.lyra" "(print \"before\")\n(import \"hoist-lib.lyra\" (secret))\n")
run("hoist: an unexported name fails before the script prints" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "secret" ARGS kinds/before-unexported.lyra)
file(WRITE "${WORK}/kinds/before-macro.lyra" "(define-macro imp (lambda () `(import \"nowhere.lyra\" (x))))\n(print \"before\")\n(imp)\n")
run("hoist: an import a macro writes takes effect where the macro call is" EXPECT_STATUS 1 EXPECT_OUT "before"
    EXPECT_ERR_CONTAINS "nowhere.lyra" ARGS kinds/before-macro.lyra)
run("hoist: a -c string is a unit" EXPECT_STATUS 0 EXPECT_OUT "8"
    ARGS -c "(print (double 4)) (import \"kinds/hoist-lib.lyra\" (double))")
run("hoist: a bad import fails before the -c string prints" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "nowhere.lyra" ARGS -c "(print \"before\") (import \"kinds/nowhere.lyra\" (x))")
run("hoist: each REPL entry is a unit" EXPECT_STATUS 0 EXPECT_OUT "()\n8"
    STDIN "(double 4) (import \"kinds/hoist-lib.lyra\" (double))\n")
run("hoist: a bad import fails before its REPL entry prints, and the session goes on" AS_PROMPT EXPECT_STATUS 0 EXPECT_OUT "3"
    EXPECT_ERR_CONTAINS "nowhere.lyra" STDIN "(print \"before\") (import \"kinds/nowhere.lyra\" (x))\n(+ 1 2)\n")

file(WRITE "${WORK}/kinds/before-begin.lyra" "(print \"before\")\n(begin (import \"nowhere.lyra\" (x)))\n")
run("hoist: an import inside a top-level begin takes effect where it is" EXPECT_STATUS 1 EXPECT_OUT "before"
    EXPECT_ERR_CONTAINS "nowhere.lyra" ARGS kinds/before-begin.lyra)

# A syntax error anywhere in a unit stops it before any of it runs (#122 Q26)
file(WRITE "${WORK}/kinds/syntax-late.lyra" "(print \"before\")\n(define x 1)\n(print x\n")
run("syntax: an error at the end of a file runs none of it" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "kinds/syntax-late.lyra:3:1: syntax error: unclosed `(`" ARGS kinds/syntax-late.lyra)
file(WRITE "${WORK}/kinds/syntax-module.lyra" "(export x)\n(define x (begin (print \"initializer\") 1))\n(define y ))\n")
file(WRITE "${WORK}/kinds/syntax-importer.lyra" "(import \"syntax-module.lyra\" (x))\n(print x)\n")
run("syntax: an error at the end of an imported module runs none of it" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "kinds/syntax-module.lyra:3:12: syntax error: unmatched `)`: there is no open `(` for it to close
    (define y ))
               ^
  imported at kinds/syntax-importer.lyra:1:1" ARGS kinds/syntax-importer.lyra)
run("syntax: an error at the end of a -c string runs none of it" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "unclosed `(`" ARGS -c "(print \"before\") (print 1")

run("file: an error in a prelude function is reported at the user's call" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "<command>:1:1: panic: car expects a list, but got 1" ARGS -c "(map (list 1 2) car)")

# ---- a name is defined once per file; only the REPL may redefine (#121) ----
file(WRITE "${WORK}/redefine.lyra" "(fn helper () \"old\")\n(fn user () (helper))\n(fn helper () \"new\")\n(print (user))\n")
run("file: defining a name twice at the top level is an error" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "redefine.lyra:3:5: panic: `helper` is defined twice at the top level (first at redefine.lyra:1:5)\; only the REPL allows redefinition" ARGS redefine.lyra)
file(WRITE "${WORK}/redefine-module.lyra" "(define x 1)\n(define x 2)\n")
run("file: a module run directly defines each name once too" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "`x` is defined twice at the top level (first at redefine-module.lyra:1:9)" ARGS redefine-module.lyra)
run("-c: defining a name twice is an error" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "`x` is defined twice at the top level (first at <command>:1:9)" ARGS -c "(define x 1) (define x 2)")
run("REPL: may redefine a name" EXPECT_STATUS 0 EXPECT_OUT "<function>
<function>
<function>
\"new\""
    STDIN "(fn helper () \"old\")\n(fn user () (helper))\n(fn helper () \"new\")\n(user)\n")
run("REPL: a define inside an expression is an error" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "panic: define is only allowed at the top level of a body or a file" STDIN "(if true (define x 1))\n")

# ---- a definition covers its whole file; the REPL is exempt (#400) ----
file(WRITE "${WORK}/whole-file.lyra" "(fn f (x) (reverse x))\n(fn reverse (x) \"mine\")\n(print (f (list 1 2)))\n")
run("file: a function above the file's own reverse calls that one" EXPECT_STATUS 0 EXPECT_OUT "mine"
    ARGS whole-file.lyra)
file(WRITE "${WORK}/too-early.lyra" "(print \"start\")\n(print (reverse '(1 2)))\n(fn reverse (x) x)\n")
run("file: a built-in name the file defines later is an error" EXPECT_STATUS 1 EXPECT_OUT "start"
    EXPECT_ERR_CONTAINS "too-early.lyra:2:9: panic: `reverse` is used before its definition: a definition in a file covers the whole file, so the built-in one isn't visible here" ARGS too-early.lyra)
file(WRITE "${WORK}/macro-late.lyra" "(define-macro def (lambda (n v) `(define ,n ,v)))\n(fn f () (reverse '(1 2)))\n(def reverse (lambda (l) 42))\n(print (f))\n")
run("file: a macro can't define a built-in name that code above uses" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "macro-late.lyra:3:6: panic: `reverse` is defined by a macro here, but code above already uses the built-in one (first at macro-late.lyra:2:11)" ARGS macro-late.lyra)
run("-c: a definition covers all of the code" EXPECT_STATUS 1 EXPECT_OUT ""
    EXPECT_ERR_CONTAINS "`reverse` is used before its definition" ARGS -c "(print (reverse '(1 2))) (define reverse 1)")
run("REPL: a built-in name works until it is redefined, also within one entry" EXPECT_STATUS 0
    EXPECT_OUT "(2 1)\n5\n5" STDIN "(reverse '(1 2)) (define reverse 5)\nreverse\n")

# ---- user definitions shadow prelude names without breaking the prelude (#286) ----
# The prelude's `map` looks `is-list` up in the prelude's root; a user's
# `is-list` lives in the program's frame under it, so only the user's code sees
# it. It answers false, so that `map` would panic if it reached it.
file(WRITE "${WORK}/shadow-name.lyra" "(define is-list (lambda (l) false))\n(print (map '(1 2 3) (lambda (x) (* x 10))))\n(print (is-list '(1 2)))\n")
run("file: redefining a prelude function shadows it for the script only" EXPECT_STATUS 0
    EXPECT_OUT "(10 20 30)\nfalse" ARGS shadow-name.lyra)
file(WRITE "${WORK}/shadow-module.lyra" "(define is-list (lambda (l) false))\n(fn main () (print (map '(1 2 3) (lambda (x) (* x 10))) (is-list '(1 2))))\n")
run("file: a module run directly shadows a prelude function the same way" EXPECT_STATUS 0
    EXPECT_OUT "(10 20 30)false" ARGS shadow-module.lyra)
run("-c: redefining a prelude function shadows it for the code only" EXPECT_STATUS 0 EXPECT_OUT "(10 20 30)false"
    ARGS -c "(define is-list (lambda (l) false)) (print (map '(1 2 3) (lambda (x) (* x 10))) (is-list '(1 2)))")
run("REPL: redefining a prelude function shadows it for the session only" EXPECT_STATUS 0
    EXPECT_OUT "<function>\n(10 20 30)\nfalse\n<function>\n(10 20 30)\n()"
    STDIN "(define is-list (lambda (l) false))\n(map '(1 2 3) (lambda (x) (* x 10)))\n(is-list '(1 2))\n(define is-list (lambda (l) nil))\n(map '(1 2 3) (lambda (x) (* x 10)))\n(is-list '(1 2))\n")
file(MAKE_DIRECTORY "${WORK}/shadowmod")
file(WRITE "${WORK}/shadowmod/m.lyra" "(export twice-all)\n(define is-list (lambda (l) false))\n(define twice-all (lambda (l) (map l (lambda (x) (* 2 x)))))\n")
file(WRITE "${WORK}/shadowmod/main.lyra" "(import \"m.lyra\" (twice-all))\n(print (twice-all '(1 2)) (is-list '(1 2)))\n")
run("file: a module's prelude shadowing stays in the module" EXPECT_STATUS 0
    EXPECT_OUT "(2 4)true" ARGS shadowmod/main.lyra)
run("-c: defining a prelude name once is not a duplicate definition" EXPECT_STATUS 0 EXPECT_OUT "3"
    ARGS -c "(define list 3) (print list)")
run("-c: defining a prelude name twice is" EXPECT_STATUS 1
    EXPECT_ERR_CONTAINS "`list` is defined twice at the top level" ARGS -c "(define list 3) (define list 4)")
run("REPL: (doc name) finds a prelude function from the session's frame" EXPECT_STATUS 0
    EXPECT_OUT "reverse: function\n  (reverse lst)\n\nA list of the elements of `lst` in reverse order.\n\n`(reverse '(1 2 3))` is `(3 2 1)`.\n()"
    STDIN "(doc reverse)\n")
run("REPL: (doc name) suggests the session's own names, not just the prelude's" EXPECT_STATUS 0
    EXPECT_OUT "1\ndoc: nothing named `myfun`\nDid you mean: myfunc\n`lyra doc --all` lists every name.\n()"
    STDIN "(define myfunc 1)\n(doc myfun)\n")

if(failures GREATER 0)
    message(FATAL_ERROR "${failures} CLI process test(s) failed")
endif()
