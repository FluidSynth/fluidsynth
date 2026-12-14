#include "test.h"
#include "utils/fluid_sys.h"

/* Non-NULL sentinel used as the initial value of the argv out-parameter, so that
 * a parser which fails to write it (leaving a stale or already-freed value in
 * place) is caught by the contract checks below. It is never dereferenced. */
static char *unset_argv[] = { NULL };

/*
 * Unit tests for fluid_shell_parse_argv_internal().
 *
 * Test cases were taken from test/command-lines.txt
 *
 * Parsing rules summary:
 *   - Outside quotes: backslash escapes the next character (any char except \n);
 *     '#' at the start of a token begins a comment that swallows the rest of the line.
 *   - Single quotes: every character is literal; no escape processing at all.
 *     A single apostrophe always ends the single-quote region.
 *   - Double quotes: only \", \\, \`, \$, and \<newline> are recognised escapes;
 *     any other \X keeps both the backslash and X.
 *   - An unterminated quote or a trailing backslash causes a parse error (FALSE).
 *   - An empty input or a line that is entirely a comment returns FALSE (no tokens).
 *   - On failure the out-parameters are always reset: *argcp == 0 and
 *     *argvp == NULL. The caller never receives a pointer that has already
 *     been released.
 *   - On success *argvp is non-NULL, holds *argcp entries and is NULL
 *     terminated, so it can always be passed to fluid_strfreev_internal().
 */

/* Verifies the outcome of parsing `line`.
 *
 * On success the vector must be non-NULL, must hold expected_argc entries
 * matching expected_argv and must also be NULL terminated, because
 * fluid_strfreev_internal() walks it until it finds the terminator.
 *
 * On failure both out-parameters must be reset, see test_failure_contract().
 */
static void check(const char *line, int expect_success, int expected_argc, const char **expected_argv)
{
    int argc = -1;
    char **argv = unset_argv;
    int result;
    int i;

    FLUID_LOG(FLUID_INFO, "parsing: %s", line);
    result = fluid_shell_parse_argv_internal(line, &argc, &argv);

    FLUID_LOG(FLUID_INFO, "result: expected=%d actual=%d", !!expect_success, !!result);
    TEST_ASSERT(!!result == !!expect_success);

    if (!expect_success)
    {
        /* Failure contract. */
        TEST_ASSERT(argc == 0);
        TEST_ASSERT(argv == NULL);

        /* Releasing the result of a failed parse must be a no-op. */
        fluid_strfreev_internal(argv);
        return;
    }

    /* Success contract: a non-empty, NULL terminated array. */
    TEST_ASSERT(argv != NULL);

    FLUID_LOG(FLUID_INFO, "argc: expected=%d actual=%d", expected_argc, argc);
    TEST_ASSERT(argc == expected_argc);

    for (i = 0; i < expected_argc; i++)
    {
        FLUID_LOG(FLUID_INFO, "arg[%d]: expected=\"%s\" actual=\"%s\"", i, expected_argv[i], argv[i]);
        TEST_ASSERT(strcmp(argv[i], expected_argv[i]) == 0);
    }

    /* Reading this slot is what used to run past the end of the allocation. */
    TEST_ASSERT(argv[argc] == NULL);

    fluid_strfreev_internal(argv);
}

static void test_command_lines(void)
{
    {
        static const char *e[] = {"help", NULL};
        check("help", 1, 1, e);
    }

    {
        static const char *e[] = {"set", "synth.reverb.room-size", "1", NULL};
        check("set synth.reverb.room-size 1", 1, 3, e);
    }

    {
        static const char *e[] = {"load", "soundfont.sf2", "0", "10", NULL};
        check("load soundfont.sf2 0 10", 1, 4, e);
    }

    {
        static const char *e[] = {"load", "test file name with single quotes", "0", NULL};
        check("load 'test file name with single quotes' 0", 1, 3, e);
    }

    {
        static const char *e[] = {"load", "test file name with double quotes", "1", NULL};
        check("load \"test file name with double quotes\" 1", 1, 3, e);
    }

    /* load 'test unterminated single quote  ->  error: unclosed single quote */
    check("load 'test unterminated single quote", 0, 0, NULL);

    /* load "test \"escaped quotes\"   inside quotes"
     * Inside double quotes, \" is a recognised escape that drops the backslash.
     * Token: test "escaped quotes"   inside quotes */
    {
        static const char *e[] = {"load", "test \"escaped quotes\"   inside quotes", NULL};
        check("load \"test \\\"escaped quotes\\\"   inside quotes\"", 1, 2, e);
    }

    /* load 'test \' impossible embedded single quote
     * Inside single quotes, backslash is always literal.  The apostrophe after
     * the backslash ends the single-quote region, giving the token "test \".
     * Tokens: load, test \, impossible, embedded, single, quote */
    {
        static const char *e[] = {"load", "test \\", "impossible", "embedded", "single", "quote", NULL};
        check("load 'test \\' impossible embedded single quote", 1, 6, e);
    }

    /* load 'test \' unterminated non-escaped'  ->  error: trailing ' opens an
     * unclosed single-quote region */
    check("load 'test \\' unterminated non-escaped'", 0, 0, NULL);

    /* comment#inside: '#' mid-token is a literal character */
    {
        static const char *e[] = {"comment#inside", NULL};
        check("comment#inside", 1, 1, e);
    }

    /* comment #outside: '#' at the start of a new token begins a comment;
     * only the first token is produced */
    {
        static const char *e[] = {"comment", NULL};
        check("comment #outside", 1, 1, e);
    }

    /* use<TAB>tabs<TAB>also: tabs are whitespace separators */
    {
        static const char *e[] = {"use", "tabs", "also", NULL};
        check("use\ttabs\talso", 1, 3, e);
    }

    /* escape\ space: backslash-space is an escaped space; the two words merge
     * into a single token */
    {
        static const char *e[] = {"escape space", NULL};
        check("escape\\ space", 1, 1, e);
    }

    /* escape \normal ch\ars: backslash before an ordinary letter is dropped */
    {
        static const char *e[] = {"escape", "normal", "chars", NULL};
        check("escape \\normal ch\\ars", 1, 3, e);
    }

    /* escape \\backslash: \\ produces a single literal backslash */
    {
        static const char *e[] = {"escape", "\\backslash", NULL};
        check("escape \\\\backslash", 1, 2, e);
    }

    /* escape \' single quote: \' outside quotes produces a literal apostrophe */
    {
        static const char *e[] = {"escape", "'", "single", "quote", NULL};
        check("escape \\' single quote", 1, 4, e);
    }

    /* escape \" double quote: \" outside quotes produces a literal double-quote */
    {
        static const char *e[] = {"escape", "\"", "double", "quote", NULL};
        check("escape \\\" double quote", 1, 4, e);
    }

    /* escape \\\ too: \\ gives one backslash, then \<space> gives an escaped
     * space; all three combine with "too" into the single token "\ too" */
    {
        static const char *e[] = {"escape", "\\ too", NULL};
        check("escape \\\\\\ too", 1, 2, e);
    }

    /* escape \<TAB>a tab: backslash-tab produces a literal tab character */
    {
        static const char *e[] = {"escape", "\ta", "tab", NULL};
        check("escape \\\ta tab", 1, 3, e);
    }

    /* escape "normal \chars and \\$ \\\$ special double quotes"
     * Inside double quotes:
     *   \c  (c not in special set) -> \c  (backslash preserved)
     *   \\$ -> \$ (backslash consumed, dollar appended as-is)
     *   \\\$-> \$ (same net result as \\$) */
    {
        static const char *e[] = {"escape", "normal \\chars and \\$ \\$ special double quotes", NULL};
        check("escape \"normal \\chars and \\\\$ \\\\\\$ special double quotes\"", 1, 2, e);
    }

    /* "embed "double quotes" and \'single quotes\' and \" \'nested\'"
     * The alternating bare double-quotes toggle in/out of double-quote mode,
     * merging everything into one token.  Inside double quotes: \' (not special)
     * keeps both chars; \" (special) drops the backslash, leaving just ". */
    {
        static const char *e[] = {"embed double", "quotes and \\'single quotes\\' and \" \\'nested\\'", NULL};
        check("\"embed \"double quotes\" and \\'single quotes\\' and \\\" \\'nested\\'\"", 1, 2, e);
    }

    /* trailing escape \  ->  error: backslash at end of input */
    check("trailing escape \\", 0, 0, NULL);

    /* empty string  ->  no tokens */
    check("", 0, 0, NULL);

    /* # comment only  ->  entire line is a comment, no tokens */
    check("# comment only", 0, 0, NULL);

    /* using exactly 10 args should not result in a buffer overflow */
    {
        static const char *e[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", NULL};
        check("1 2 3 4 5 6 7 8 9 0", 1, 10, e);
    }
}

/* Parses `count` identical whitespace separated tokens ("x x x ...") and checks
 * that the vector is complete, correctly terminated and freeable.
 *
 * The argv array grows in blocks of ten; while the growth check was off by one,
 * an exact multiple of the block size left no room for the NULL terminator. */
static void check_token_count(int count)
{
    int argc = -1;
    char **argv = unset_argv;
    char *line;
    int offset = 0;
    int i;

    line = (char *)FLUID_MALLOC((size_t)count * 2 + 1);
    TEST_ASSERT(line != NULL);

    for (i = 0; i < count; i++)
    {
        if (i > 0)
            line[offset++] = ' ';

        line[offset++] = 'x';
    }

    line[offset] = '\0';

    FLUID_LOG(FLUID_INFO, "parsing %d tokens", count);
    TEST_ASSERT(fluid_shell_parse_argv_internal(line, &argc, &argv) == TRUE);
    TEST_ASSERT(argv != NULL);
    TEST_ASSERT(argc == count);

    for (i = 0; i < count; i++)
    {
        TEST_ASSERT(strcmp(argv[i], "x") == 0);
    }

    /* Also walks one slot past the tokens, exactly like the reported crash. */
    TEST_ASSERT(argv[argc] == NULL);

    fluid_strfreev_internal(argv);
    FLUID_FREE(line);
}

static void test_argv_termination(void)
{
    /* Exact multiples of the growth block and their immediate neighbours. */
    static const int counts[] = { 1, 9, 10, 11, 19, 20, 21, 30, 41 };
    size_t i;

    for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
    {
        check_token_count(counts[i]);
    }
}

/* Every failure path has to reset both out-parameters, including the ones that
 * reject the input before a single token has been looked at. */
static void test_failure_contract(void)
{
    int argc;
    char **argv;

    /* NULL command line. */
    argc = -1;
    argv = unset_argv;
    TEST_ASSERT(fluid_shell_parse_argv_internal(NULL, &argc, &argv) == FALSE);
    TEST_ASSERT(argc == 0);
    TEST_ASSERT(argv == NULL);

    /* Empty command line, rejected before the token buffer is allocated. */
    argc = -1;
    argv = unset_argv;
    TEST_ASSERT(fluid_shell_parse_argv_internal("", &argc, &argv) == FALSE);
    TEST_ASSERT(argc == 0);
    TEST_ASSERT(argv == NULL);

    /* Missing out-parameters are rejected, not dereferenced. */
    argv = NULL;
    TEST_ASSERT(fluid_shell_parse_argv_internal("help", NULL, &argv) == FALSE);
    argc = 0;
    TEST_ASSERT(fluid_shell_parse_argv_internal("help", &argc, NULL) == FALSE);

    /* Freeing a NULL vector is a no-op. */
    fluid_strfreev_internal(NULL);
}

/* A single token longer than the argv array has slots, exercising the token
 * buffer sizing and the append() path. */
static void test_long_token(void)
{
    enum { TOKEN_LENGTH = 4096 };
    int argc = -1;
    char **argv = unset_argv;
    char *line;

    line = (char *)FLUID_MALLOC(TOKEN_LENGTH + 1);
    TEST_ASSERT(line != NULL);

    FLUID_MEMSET(line, 'a', TOKEN_LENGTH);
    line[TOKEN_LENGTH] = '\0';

    TEST_ASSERT(fluid_shell_parse_argv_internal(line, &argc, &argv) == TRUE);
    TEST_ASSERT(argv != NULL);
    TEST_ASSERT(argc == 1);
    TEST_ASSERT(strlen(argv[0]) == (size_t)TOKEN_LENGTH);
    TEST_ASSERT(argv[argc] == NULL);

    fluid_strfreev_internal(argv);
    FLUID_FREE(line);
}

/* Parse one line without asserting specific output; used for fuzz/robustness testing. */
static void fuzz_line(const char *line)
{
    int argc = -1;
    char **argv = unset_argv;

    if (fluid_shell_parse_argv_internal(line, &argc, &argv))
    {
        TEST_ASSERT(argv != NULL);
        TEST_ASSERT(argc > 0);
        TEST_ASSERT(argv[argc] == NULL);
        fluid_strfreev_internal(argv);
    }
    else
    {
        /* Even for arbitrary input the parser must hand back something that is
         * safe to release instead of a dangling pointer. */
        TEST_ASSERT(argc == 0);
        TEST_ASSERT(argv == NULL);
    }
}

/* Read a file and pass each line to fuzz_line() to verify that the parser
 * does not crash or leak on arbitrary input. */
static void fuzz_file(const char *name)
{
    FILE *file;
    char *buffer;
    const int max_length = 100000;
    int read_count;
    char *line;
    char *search;
    char *end;

    file = FLUID_FOPEN(name, "rb");
    TEST_ASSERT(file != NULL);

    buffer = (char *)FLUID_MALLOC(max_length + 1);
    TEST_ASSERT(buffer != NULL);

    read_count = (int)FLUID_FREAD(buffer, 1, max_length, file);
    TEST_ASSERT(FLUID_FCLOSE(file) == 0);
    TEST_ASSERT(read_count > 0);

    buffer[read_count] = '\0';
    line = buffer;
    end = buffer + read_count;

    for (search = buffer; search <= end; search++)
    {
        if (*search == '\n' || *search == '\0')
        {
            *search = '\0';
            fuzz_line(line);
            line = search + 1;
        }
    }

    FLUID_FREE(buffer);
}

int main(void)
{
    test_failure_contract();
    test_command_lines();
    test_argv_termination();
    test_long_token();
    fuzz_file(TEST_MIDI_UTF8); /* throw some binary data at the parser as well */
    return EXIT_SUCCESS;
}
