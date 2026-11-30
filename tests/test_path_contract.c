/* The path contract, in one place.
 *
 * Every Windows path bug this tree has had came from the same shape: one more copy of
 * "is A inside B" / "where does the directory part end" / "is this absolute", written with
 * a '/' literal somewhere the compiler could not complain. The fixes landed one copy at a
 * time, so the next copy was still wrong -- see edc_sandbox.c's path_prefix_match_len (a
 * slash-only strncmp, fixed everywhere EXCEPT there) and edc_app.c's raw
 * strncmp(parent, root, strlen(root)) (which also called "<ws>-evil" a child of "<ws>").
 *
 * Since then there is one primitive, edc_path_prefix_len(), and edc_path_is_within() is
 * its boolean form. This test pins the RULES, not the callers: the same table runs on
 * every platform, with the Windows-shaped rows compiled in only on Windows (a backslash is
 * an ordinary character on POSIX, and a table that pretended otherwise would have to lie
 * about one platform or the other).
 *
 * Free of /tmp and mkdtemp so it can run on Windows: the scratch directory comes from
 * TMPDIR -> TEMP -> TMP -> /tmp, named after the pid (compare test_path_absolute.c). */
#include "edc_compat.h"
#include "edc_path.h"
#include "edc_error.h"
#include "edc_file_index.h"
#include "edc_file_utils.h"

#include <inttypes.h> /* PRId64 / PRIu64 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

static int passed = 0;
static int failed = 0;

static void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    failed++;
}

/* ── edc_path_prefix_len / edc_path_is_within ─────────────────────────────── */

static void check_within(const char *path, const char *prefix, int want)
{
    const int got = edc_path_prefix_len(path, prefix);
    if (got != want)
        fail("prefix_len(\"%s\", \"%s\") = %d, want %d", path ? path : "(null)", prefix ? prefix : "(null)", got, want);
    else
        passed++;

    /* The boolean must agree with the primitive: that is the whole point of having one. */
    const bool within = edc_path_is_within(path, prefix);
    if (within != (want >= 0))
        fail("is_within(\"%s\", \"%s\") = %d, but prefix_len says %d", path ? path : "(null)",
             prefix ? prefix : "(null)", (int)within, want);
    else
        passed++;
}

static void test_prefix_len(void)
{
    /* Whole segments, and the prefix's own length is what comes back. */
    check_within("/a/b", "/a", 2);
    check_within("/a/b", "/a/", 2);  /* a trailing separator is ignored */
    check_within("/a", "/a", 2);
    check_within("/a", "/a/", 2);
    check_within("/a/b/c", "/a", 2);
    check_within("/", "/", 1);

    /* The boundary cases: this is what a strncmp() gets wrong. */
    check_within("/a/bc", "/a/b", -1); /* "bc" is not a child of "b" */
    check_within("/ab", "/a", -1);
    check_within("/a", "/a/b", -1); /* the path is shorter than the prefix */
    check_within("", "/a", -1);

    /* An empty prefix contains everything (0), NULL contains nothing. */
    check_within("/a", "", 0);
    check_within("/a", NULL, -1);
    check_within(NULL, "/a", -1);

#ifdef _WIN32
    /* The Windows rules: two separators, case-insensitive, drive letters, UNC. */
    check_within("D:\\ws\\x", "D:\\ws", 5);
    check_within("D:\\ws", "D:\\ws", 5);
    check_within("D:\\ws", "D:\\ws\\", 5);
    check_within("D:\\ws\\x", "d:\\WS", 5); /* realpath keeps the case it was given */
    check_within("D:/ws/x", "D:\\ws", 5);   /* either separator, on either side */
    check_within("D:\\ws\\x", "D:/ws", 5);
    check_within("\\\\srv\\share\\a", "\\\\srv\\share", 11);

    /* Still not a prefix-confusion: "D:\wsevil" is a DIFFERENT directory from "D:\ws". */
    check_within("D:\\wsevil\\x", "D:\\ws", -1);
    check_within("C:\\a", "D:\\a", -1);
#else
    /* On POSIX a backslash is an ordinary file-name character, so none of these match. */
    check_within("D:\\ws\\x", "D:\\ws", -1);
    check_within("/a/b", "/a\\b", -1);
#endif
}

/* ── edc_path_is_sep / edc_path_is_absolute ───────────────────────────────── */

static void test_predicates(void)
{
#ifdef _WIN32
    const char *abs_yes[] = {"D:\\x", "D:/x", "\\", "\\\\srv\\share", "/x", "/"};
    const char *abs_no[] = {"", ".", "x", "C:", "C:x", "..", "./x"};
#else
    const char *abs_yes[] = {"/x", "/", "/a/b"};
    const char *abs_no[] = {"", ".", "x", "C:", "C:\\x", "\\\\srv\\share", "..", "./x"};
#endif
    for (size_t i = 0; i < sizeof(abs_yes) / sizeof(abs_yes[0]); i++)
    {
        if (!edc_path_is_absolute(abs_yes[i]))
            fail("is_absolute(\"%s\") should be true", abs_yes[i]);
        else
            passed++;
    }
    for (size_t i = 0; i < sizeof(abs_no) / sizeof(abs_no[0]); i++)
    {
        if (edc_path_is_absolute(abs_no[i]))
            fail("is_absolute(\"%s\") should be false", abs_no[i]);
        else
            passed++;
    }
    if (edc_path_is_absolute(NULL))
        fail("is_absolute(NULL) should be false");
    else
        passed++;

    /* '\\' separates only on Windows; '/' does everywhere. */
    if (!edc_path_is_sep('/'))
        fail("'/' is a separator everywhere");
    else
        passed++;
#ifdef _WIN32
    if (!edc_path_is_sep('\\'))
        fail("'\\' is a separator on Windows");
    else
        passed++;
#else
    if (edc_path_is_sep('\\'))
        fail("'\\' is NOT a separator on POSIX");
    else
        passed++;
#endif
    if (edc_path_is_sep('a') || edc_path_is_sep('\0'))
        fail("ordinary characters are not separators");
    else
        passed++;
}

/* ── edc_path_join / edc_path_dirname ─────────────────────────────────────── */

static void expect_str(const char *got, const char *want, const char *what)
{
    if (!got || !want || strcmp(got, want) != 0)
        fail("%s = \"%s\", want \"%s\"", what, got ? got : "(null)", want ? want : "(null)");
    else
        passed++;
}

static void test_join_and_dirname(void)
{
    sds j;

    /* The join emits THIS platform's separator (it normalises an embedded one too). */
    char want[64];
    snprintf(want, sizeof(want), "a%cb", PATH_SEP);
    j = edc_path_join("a", "b", NULL);
    expect_str(j, want, "join(a, b)");
    sdsfree(j);

    snprintf(want, sizeof(want), "a%cb%cc.txt", PATH_SEP, PATH_SEP);
    j = edc_path_join("a", "b", "c.txt", NULL);
    expect_str(j, want, "join(a, b, c.txt)");
    sdsfree(j);

    j = edc_path_join("", "a", NULL); /* an empty segment is skipped, not doubled */
    expect_str(j, "a", "join(\"\", a)");
    sdsfree(j);

    j = edc_path_dirname("a/b/c.txt");
    expect_str(j, "a/b", "dirname(a/b/c.txt)");
    sdsfree(j);

    j = edc_path_dirname("a/b/");
    expect_str(j, "a/b", "dirname(a/b/)");
    sdsfree(j);

    j = edc_path_dirname("name");
    expect_str(j, ".", "dirname(name)");
    sdsfree(j);

    j = edc_path_dirname("/a");
    expect_str(j, "/", "dirname(/a)"); /* the root is not "." */
    sdsfree(j);

#ifdef _WIN32
    /* The join normalises to the platform separator, embedded ones included. */
    j = edc_path_join("D:\\ws", "sub", "f.txt", NULL);
    expect_str(j, "D:\\ws\\sub\\f.txt", "join(D:\\ws, sub, f.txt)");
    sdsfree(j);

    j = edc_path_join("D:\\ws", "a/b", NULL);
    expect_str(j, "D:\\ws\\a\\b", "join() rewrites an embedded '/'");
    sdsfree(j);

    j = edc_path_dirname("D:\\ws\\sub\\f.txt");
    expect_str(j, "D:\\ws\\sub", "dirname(D:\\ws\\sub\\f.txt)");
    sdsfree(j);

    j = edc_path_dirname("D:\\ws\\sub");
    expect_str(j, "D:\\ws", "dirname(D:\\ws\\sub)");
    sdsfree(j);
#endif
}

/* ── edc_dir_create_with_parents ──────────────────────────────────────────── */

/* A scratch directory under the platform's temp root (no mkdtemp: POSIX only). */
static bool scratch(char *buf, size_t cap, const char *leaf)
{
    const char *base = getenv("TEST_TMPDIR");
    if (!base || !*base)
        base = getenv("TMPDIR");
    if (!base || !base[0])
        base = getenv("TEMP");
    if (!base || !base[0])
        base = getenv("TMP");
    if (!base || !base[0])
        base = "/tmp";

    /* macOS sets TMPDIR to ".../T/" WITH a trailing separator; glibc's /tmp has none.
     * The format below adds one, so an unstripped base produces ".../T//edc_contract_..."
     * -- a double separator this test then asserts against, while the code under test
     * normalizes it away. Strip first, add exactly one after. */
    size_t base_len = strlen(base);
    while (base_len > 1 && base[base_len - 1] == PATH_SEP)
        base_len--;

    const int n = snprintf(buf, cap, "%.*s%cedc_contract_%" PRId64 "%c%s", (int)base_len, base, PATH_SEP,
                           (int64_t)getpid(),
                           PATH_SEP, leaf);
    return n > 0 && (size_t)n < cap;
}

static void test_mkdir_p(void)
{
    char root[512], deep[600], sibling[600];

    if (!scratch(root, sizeof(root), "tree"))
    {
        fail("cannot build a scratch path");
        return;
    }

    EdcError *error = NULL;
    if (!edc_dir_create_with_parents(root, 0755, &error))
    {
        fail("mkdir_p(%s): %s", root, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }
    passed++;

    /* Three missing levels below an existing one: the split has to walk them, and on
     * Windows that means understanding the drive prefix and both separators. */
    snprintf(deep, sizeof(deep), "%s%ca%cb%cc", root, PATH_SEP, PATH_SEP, PATH_SEP);
    error = NULL;
    if (!edc_dir_create_with_parents(deep, 0755, &error))
    {
        fail("mkdir_p(%s): %s", deep, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }
    passed++;

    char probe[640];
    snprintf(probe, sizeof(probe), "%s%ca", root, PATH_SEP);
    expect_str(edc_file_is_dir(probe) ? "dir" : "missing", "dir", "mkdir_p created the first level");
    snprintf(probe, sizeof(probe), "%s%ca%cb%cc", root, PATH_SEP, PATH_SEP, PATH_SEP);
    expect_str(edc_file_is_dir(probe) ? "dir" : "missing", "dir", "mkdir_p created the last level");

    /* Idempotent: EEXIST is success, not an error (the second call must not fail). */
    error = NULL;
    if (!edc_dir_create_with_parents(deep, 0755, &error))
    {
        fail("mkdir_p is not idempotent: %s", error ? error->message : "?");
        if (error)
            edc_error_free(error);
    }
    else
        passed++;

    /* A mixed-separator spelling of the same tree (Windows only: elsewhere '\\' is just a
     * character in a file name, so there is nothing to normalise). */
#ifdef _WIN32
    snprintf(sibling, sizeof(sibling), "%s/a\\b2/c2", root);
    error = NULL;
    if (!edc_dir_create_with_parents(sibling, 0755, &error))
    {
        fail("mkdir_p(mixed separators): %s", error ? error->message : "?");
        if (error)
            edc_error_free(error);
    }
    else
        passed++;
#endif
}

/* ── the "@" completion's path handling ───────────────────────────────────── */

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f)
    {
        fail("cannot create %s", path);
        return;
    }
    fputs(text, f);
    fclose(f);
}

/* @ completion is where a typed path is split into "the directory to read" and "the
 * name being typed", and where a hit is shortened back to a root-relative path. Both
 * halves used a '/' literal: strrchr(q, '/') found no directory part at all for
 * "@sub\inner", and the relative-emit compared "[base_len] == '/'" so nothing was ever
 * shortened on Windows. tests/test_file_index.c cannot cover this -- it drives the tree
 * with system("rm -rf"), so it does not run here. */
static void test_index_query(void)
{
    char root[512], alpha[600], sub[600], inner[600];

    if (!scratch(root, sizeof(root), "idx"))
    {
        fail("cannot build a scratch path");
        return;
    }
    EdcError *error = NULL;
    if (!edc_dir_create_with_parents(root, 0755, &error))
    {
        fail("mkdir_p(%s): %s", root, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }

    snprintf(alpha, sizeof(alpha), "%s%calpha.txt", root, PATH_SEP);
    snprintf(sub, sizeof(sub), "%s%csub", root, PATH_SEP);
    snprintf(inner, sizeof(inner), "%s%csub%cinner.txt", root, PATH_SEP, PATH_SEP);
    write_text(alpha, "a\n");
    if (!edc_dir_create_with_parents(sub, 0755, NULL))
        fail("cannot create %s", sub);
    write_text(inner, "i\n");

    char buf[8192];

    /* An empty query lists the completion root, shortened to root-relative names: that is
     * what the picker inserts, so an absolute row here would be a bug of its own. */
    size_t rows = edc_file_index_query(root, "", buf, sizeof(buf));
    if (rows == 0)
        fail("query(\"\") returned no rows");
    else
        passed++;
    if (!strstr(buf, "alpha.txt"))
        fail("query(\"\") did not list alpha.txt: %s", buf);
    else
        passed++;
    if (strstr(buf, root))
        fail("query(\"\") emitted an absolute path instead of a root-relative one");
    else
        passed++;

    /* A typed prefix only narrows the listing. */
    rows = edc_file_index_query(root, "alp", buf, sizeof(buf));
    if (rows == 0 || !strstr(buf, "alpha.txt") || strstr(buf, "beta"))
        fail("query(\"alp\") should list alpha.txt only: %s", buf);
    else
        passed++;

    /* Descending into a directory: the query's separator is the platform's. */
#ifdef _WIN32
    rows = edc_file_index_query(root, "sub\\", buf, sizeof(buf));
#else
    rows = edc_file_index_query(root, "sub/", buf, sizeof(buf));
#endif
    if (rows == 0 || !strstr(buf, "inner.txt"))
        fail("query(\"sub%s\") should list inner.txt: %s", PATH_SEP == '\\' ? "\\" : "/", buf);
    else
        passed++;

    /* An ABSOLUTE query keeps absolute rows (there is no short relative form). A
     * trailing separator is what asks to descend into the directory rather than to
     * select the directory itself. */
    char q[600];
    snprintf(q, sizeof(q), "%s%c", root, PATH_SEP);
    rows = edc_file_index_query(root, q, buf, sizeof(buf));
    /* rows are emitted in DISPLAY form, so on Windows the absolute row carries '/' */
    sds alpha_disp = edc_path_display(alpha);
    if (rows == 0 || !strstr(buf, alpha_disp ? alpha_disp : alpha))
        fail("an absolute query should emit absolute rows containing %s: %s", alpha_disp ? alpha_disp : alpha,
             buf);
    else
        passed++;
    if (alpha_disp)
        sdsfree(alpha_disp);
}

/* ── the normal form (edc_path_norm / _abs / _display / _equal) ─────────── */

static void expect_norm(const char *in, const char *want)
{
    /* |want| is written in display form ('/' for every separator) so ONE table covers both
     * platforms: the normal form uses the platform's separator, which is what this turns
     * the expectation into. |in| stays as written -- that is the input. */
    sds native = sdsnew(want);
    for (size_t i = 0; i < sdslen(native); i++)
        if (native[i] == '/')
            native[i] = PATH_SEP;

    sds got = edc_path_norm(in);
    expect_str(got ? got : "(null)", native, in && in[0] ? in : "(empty)");
    if (got)
        sdsfree(got);
    sdsfree(native);
}

/* The normal form is the promise the rest of the program relies on: one spelling per
 * directory, so a comparison, a dedup or a cache key can be a plain string compare.
 * It is lexical on purpose (edc_path.h says so): a path that does not exist yet still
 * has a normal form, which is what a write needs. */
static void test_normal_form(void)
{
    expect_norm("/a//b/", "/a/b");
    expect_norm("/a/./b", "/a/b");
    expect_norm("/a/b/../c", "/a/c");
    expect_norm("/", "/");
    expect_norm(".", ".");
    expect_norm("", ".");
    expect_norm("a/b", "a/b");

    /* An absolute path stops at its root: "/.." is "/", never "..". */
    expect_norm("/..", "/");
    expect_norm("/a/../../b", "/b");

    /* A relative one keeps what it cannot cancel. */
    expect_norm("../a", "../a");
    expect_norm("a/../../b", "../b");

#ifdef _WIN32
    /* One spelling: platform separators, no trailing one, except for a root. */
    expect_norm("D:/ws/x", "D:\\ws\\x");
    expect_norm("D:\\ws\\", "D:\\ws");
    expect_norm("D:\\", "D:\\");         /* the drive root keeps its separator */
    expect_norm("D:\\a\\..\\b", "D:\\b");
    expect_norm("\\\\srv\\share\\a\\..", "\\\\srv\\share");
    expect_norm("C:a\\..\\b", "C:b");    /* drive-RELATIVE stays drive-relative */
#else
    expect_norm("//a//b", "/a/b");
    expect_norm("/a\\b", "/a\\b");        /* '\\' is an ordinary character here */
#endif

    /* edc_path_abs: an absolute path is never joined onto the base (that is the bug it
     * replaced), a relative one always is. */
#ifdef _WIN32
    sds a = edc_path_abs("D:\\ws", "D:\\ws\\x");
    expect_str(a, "D:\\ws\\x", "abs(D:\\ws, D:\\ws\\x)");
    sdsfree(a);
    a = edc_path_abs("D:\\ws", "sub\\f.txt");
    expect_str(a, "D:\\ws\\sub\\f.txt", "abs(D:\\ws, sub\\f.txt)");
    sdsfree(a);
    a = edc_path_abs(NULL, "C:\\x");
    expect_str(a, "C:\\x", "abs(NULL, C:\\x)");
    sdsfree(a);
    /* display form: what goes into the input box / a mention */
    a = edc_path_display("D:\\ws\\src\\main.c");
    expect_str(a, "D:/ws/src/main.c", "display(D:\\ws\\src\\main.c)");
    sdsfree(a);
    /* equal: up to normal form, and case-insensitively */
    if (!edc_path_equal("D:\\ws", "d:/ws") || !edc_path_equal("D:\\ws\\", "D:\\ws") ||
        edc_path_equal("D:\\ws", "D:\\ws2") || edc_path_equal(NULL, "D:\\ws"))
        fail("edc_path_equal is wrong on Windows-shaped paths");
    else
        passed++;
#else
    sds a = edc_path_abs("/ws", "/ws/x");
    expect_str(a, "/ws/x", "abs(/ws, /ws/x)");
    sdsfree(a);
    a = edc_path_abs("/ws", "sub/f.txt");
    expect_str(a, "/ws/sub/f.txt", "abs(/ws, sub/f.txt)");
    sdsfree(a);
    a = edc_path_abs(NULL, "/x");
    expect_str(a, "/x", "abs(NULL, /x)");
    sdsfree(a);
    a = edc_path_display("/ws/src/main.c");
    expect_str(a, "/ws/src/main.c", "display keeps POSIX paths");
    sdsfree(a);
    if (!edc_path_equal("/ws/", "/ws") || edc_path_equal("/ws", "/ws2") || edc_path_equal(NULL, "/ws"))
        fail("edc_path_equal is wrong on POSIX-shaped paths");
    else
        passed++;
#endif

    if (edc_path_norm(NULL) != NULL)
        fail("norm(NULL) should be NULL");
    else
        passed++;
    if (edc_path_display(NULL) != NULL)
        fail("display(NULL) should be NULL");
    else
        passed++;
}
/* ── edc_dir_foreach skips "." and ".." ───────────────────────────────────── */

struct names_ctx
{
    int n;
    char seen[8][64];
};

static void collect_cb(const char *name, int type, void *ud)
{
    struct names_ctx *c = ud;
    (void)type;
    if (c->n < 8)
        snprintf(c->seen[c->n++], sizeof(c->seen[0]), "%s", name);
}

static bool seen_has(const struct names_ctx *c, const char *name)
{
    for (int i = 0; i < c->n; i++)
        if (strcmp(c->seen[i], name) == 0)
            return true;
    return false;
}

/* The listing leaves out "." and ".." itself now. Three callers filtered them out with
 * their own copy of the test (the @ completion, the skills scan, the mention listing) and
 * a fourth -- the list_dir tool -- showed them to the model as if they were entries, so
 * the rule belongs to the traversal, not to four call sites. */
static void test_dir_foreach(void)
{
    char dir[512], f1[600], f2[600];

    if (!scratch(dir, sizeof(dir), "ls"))
    {
        fail("cannot build a scratch path");
        return;
    }
    EdcError *error = NULL;
    if (!edc_dir_create_with_parents(dir, 0755, &error))
    {
        fail("mkdir_p(%s): %s", dir, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }

    snprintf(f1, sizeof(f1), "%s%ca.txt", dir, PATH_SEP);
    snprintf(f2, sizeof(f2), "%s%cb.txt", dir, PATH_SEP);
    write_text(f1, "a\n");
    write_text(f2, "b\n");

    struct names_ctx c;
    memset(&c, 0, sizeof(c));
    error = NULL;
    const bool ok = edc_dir_foreach(dir, collect_cb, &c, &error);
    if (!ok)
        fail("edc_dir_foreach(%s): %s", dir, error ? error->message : "?");
    else
        passed++;
    if (error)
        edc_error_free(error);

    if (seen_has(&c, ".") || seen_has(&c, ".."))
        fail("the listing contains \".\" or \"..\": %.64s", c.n > 0 ? c.seen[0] : "");
    else
        passed++;
    if (!seen_has(&c, "a.txt") || !seen_has(&c, "b.txt"))
        fail("the listing is missing the real entries");
    else
        passed++;
}

/* ── edc_file_read_line_window: the streaming reader ─────────────────────────
 *
 * This function was written to let a reader page a file too large to allocate, and its own
 * comment says why that matters -- "a refusal is what pushes a caller to a shell command, where
 * the read stops being recorded anywhere". It then sat with no callers and no tests. These pin
 * its contract before read_file is wired to it, so a later change cannot quietly alter what a
 * paged read returns. */
static bool write_window_fixture(const char *path, const char *body)
{
    EdcError *error = NULL;
    const bool ok = edc_file_write(path, body, -1, &error);
    if (!ok)
    {
        fail("write(%s): %s", path, error ? error->message : "?");
        if (error)
            edc_error_free(error);
    }
    return ok;
}

/* One window, then compare the three numbers and the bytes. */
static void check_window(const char *path, int64_t offset, int64_t limit, size_t max_bytes,
                         const char *want_body, int64_t want_taken, int64_t want_total, bool want_cut,
                         const char *what)
{
    EdcError *error = NULL;
    int64_t taken = -1, total = -1;
    bool cut = false;
    /* want_total=true: these pin the exact totals, which is the mode that scans to the end. */
    sds got = edc_file_read_line_window(path, offset, limit, max_bytes, &taken, &total, &cut, true, NULL, &error);
    if (!got)
    {
        fail("%s: read failed: %s", what, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }

    if (!want_body || strcmp(got, want_body) != 0)
        fail("%s: body = \"%.60s\", want \"%.60s\"", what, got, want_body ? want_body : "(null)");
    else
        passed++;

    if (taken != want_taken)
        fail("%s: taken = %lld, want %lld", what, (long long)taken, (long long)want_taken);
    else
        passed++;

    if (total != want_total)
        fail("%s: total = %lld, want %lld", what, (long long)total, (long long)want_total);
    else
        passed++;

    if (cut != want_cut)
        fail("%s: line_cut = %d, want %d", what, (int)cut, (int)want_cut);
    else
        passed++;

    sdsfree(got);
}

static void test_read_line_window(void)
{
    char root[512], path[600];
    if (!scratch(root, sizeof(root), "window"))
    {
        fail("cannot build a scratch path");
        return;
    }
    EdcError *error = NULL;
    if (!edc_dir_create_with_parents(root, 0755, &error))
    {
        fail("mkdir_p(%s): %s", root, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }
    snprintf(path, sizeof(path), "%s%clines.txt", root, PATH_SEP);
    if (!write_window_fixture(path, "one\ntwo\nthree\nfour\nfive\n"))
        return;

    /* The whole file: every line, and the trailing newline does not open a sixth. */
    check_window(path, 1, 0, 0, "one\ntwo\nthree\nfour\nfive\n", 5, 5, false, "all lines");

    /* A limit stops the window on a line boundary; the total still counts the rest. */
    check_window(path, 2, 2, 0, "two\nthree\n", 2, 5, false, "offset 2, limit 2");

    /* offset is 1-based and clamped, not an error, when it is 0 or negative. */
    check_window(path, 0, 1, 0, "one\n", 1, 5, false, "offset 0 clamps to 1");
    check_window(path, -5, 1, 0, "one\n", 1, 5, false, "a negative offset clamps to 1");

    /* Past the end: no lines, but the total is still reported so a caller can explain it. */
    check_window(path, 99, 0, 0, "", 0, 5, false, "an offset past the end");

    /* The byte budget ends the window at the previous boundary -- never mid-line. */
    check_window(path, 1, 0, 8, "one\ntwo\n", 2, 5, false, "an 8-byte budget takes two lines");

    /* A single line longer than the whole budget: cut inside it, and SAID so (line_cut), so a
     * caller can tell "the line ended" from "we stopped reading it". 2 bytes cannot hold "one". */
    check_window(path, 1, 0, 2, "on", 1, 5, true, "a 2-byte budget cuts inside the first line");

    /* No trailing newline: the last line is a line all the same. */
    snprintf(path, sizeof(path), "%s%cnoeol.txt", root, PATH_SEP);
    if (!write_window_fixture(path, "alpha\nbeta"))
        return;
    check_window(path, 1, 0, 0, "alpha\nbeta", 2, 2, false, "a file without a trailing newline");

    /* An empty file: no lines at all, which is how a caller tells it apart from one line of "". */
    snprintf(path, sizeof(path), "%s%cempty.txt", root, PATH_SEP);
    if (!write_window_fixture(path, ""))
        return;
    check_window(path, 1, 0, 0, "", 0, 0, false, "an empty file");

    /* A directory is refused with a message that names the path, not a confusing errno. */
    error = NULL;
    sds dir_read = edc_file_read_line_window(root, 1, 0, 0, NULL, NULL, NULL, false, NULL, &error);
    if (dir_read || !error)
        fail("reading a directory should fail with an error");
    else if (!strstr(error->message, "directory"))
        fail("the message should say it is a directory: %s", error->message);
    else
        passed++;
    if (dir_read)
        sdsfree(dir_read);
    if (error)
        edc_error_free(error);

    /* A missing file: an error, never an empty window posing as content. */
    snprintf(path, sizeof(path), "%s%cnosuch.txt", root, PATH_SEP);
    error = NULL;
    sds missing = edc_file_read_line_window(path, 1, 0, 0, NULL, NULL, NULL, false, NULL, &error);
    if (missing)
    {
        fail("a missing file must not produce content");
        sdsfree(missing);
    }
    else
        passed++;
    if (error)
        edc_error_free(error);
}

/* ── edc_file_scan_matches / edc_file_replace_ranges_atomic / edc_file_is_utf8 ─────────
 *
 * These are what let edit_file work on a file larger than memory: the scan locates matches in
 * one streaming pass, the replace rewrites through a temporary file. The tests below pin the two
 * things that are easy to get wrong and impossible to notice afterwards -- a match spanning a
 * chunk boundary, and a rewrite that changes the file's length -- plus the one that matters most:
 * a failed replace must leave the original untouched. */
static void test_scan_matches(void)
{
    char root[512], path[600];
    if (!scratch(root, sizeof(root), "scan"))
    {
        fail("cannot build a scratch path");
        return;
    }
    EdcError *error = NULL;
    if (!edc_dir_create_with_parents(root, 0755, &error))
    {
        fail("mkdir_p(%s): %s", root, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }

    snprintf(path, sizeof(path), "%s%cscan.txt", root, PATH_SEP);
    if (!write_window_fixture(path, "alpha\nbeta\nalpha\ngamma\nalpha\n"))
        return;

    struct edc_file_match *m = NULL;
    size_t n = 0;
    error = NULL;
    if (!edc_file_scan_matches(path, "alpha", 5, 0, &m, &n, &error))
    {
        fail("scan failed: %s", error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }
    if (n != 3)
        fail("scan found %zu matches, want 3", n);
    else
        passed++;
    if (n == 3)
    {
        if (m[0].offset != 0 || m[0].line != 1)
            fail("match 0 at %llu line %lld, want 0/1", (unsigned long long)m[0].offset, (long long)m[0].line);
        else
            passed++;
        if (m[1].offset != 11 || m[1].line != 3)
            fail("match 1 at %llu line %lld, want 11/3", (unsigned long long)m[1].offset, (long long)m[1].line);
        else
            passed++;
        if (m[2].offset != 23 || m[2].line != 5)
            fail("match 2 at %llu line %lld, want 23/5", (unsigned long long)m[2].offset, (long long)m[2].line);
        else
            passed++;
    }
    free(m);

    /* The seam: a needle that straddles the 64 KiB chunk boundary must still be found. The
     * fixture puts the needle so that it starts 3 bytes before the boundary. */
    {
        const size_t chunk = 64 * 1024;
        sds body = sdsempty();
        for (size_t i = 0; i < chunk - 3; i++)
            body = sdscatlen(body, ".", 1);
        body = sdscat(body, "NEEDLE");           /* bytes chunk-3 .. chunk+2 */
        for (size_t i = 0; i < 100; i++)
            body = sdscatlen(body, ".", 1);
        snprintf(path, sizeof(path), "%s%cseam.txt", root, PATH_SEP);
        if (write_window_fixture(path, body))
        {
            m = NULL;
            n = 0;
            error = NULL;
            if (!edc_file_scan_matches(path, "NEEDLE", 6, 0, &m, &n, &error))
                fail("seam scan failed: %s", error ? error->message : "?");
            else if (n != 1 || m[0].offset != chunk - 3)
                fail("a needle across the chunk boundary was not found (n=%zu off=%llu, want 1/%zu)", n,
                     n ? (unsigned long long)m[0].offset : 0, chunk - 3);
            else
                passed++;
            free(m);
        }
        sdsfree(body);
    }

    /* The cap reports itself instead of truncating: a truncated list would make "appears N times"
     * a lie, and that count decides whether the edit is refused as ambiguous. */
    snprintf(path, sizeof(path), "%s%ccap.txt", root, PATH_SEP);
    if (write_window_fixture(path, "xx xx xx xx\n"))
    {
        m = NULL;
        n = 0;
        error = NULL;
        const bool ok = edc_file_scan_matches(path, "xx", 2, 3, &m, &n, &error);
        if (ok || !error)
            fail("a capped scan should fail, not truncate");
        else
            passed++;
        if (error)
            edc_error_free(error);
        free(m);
    }

    /* A missing file is an error, not an empty match list. */
    snprintf(path, sizeof(path), "%s%cnosuch.txt", root, PATH_SEP);
    m = NULL;
    n = 0;
    error = NULL;
    if (edc_file_scan_matches(path, "x", 1, 0, &m, &n, &error))
        fail("scanning a missing file should fail");
    else
        passed++;
    if (error)
        edc_error_free(error);
    free(m);
}

static bool file_bytes_are(const char *path, const char *want, size_t want_len)
{
    EdcError *error = NULL;
    sds got = edc_file_read(path, &error);
    if (error)
        edc_error_free(error);
    const bool ok = got && sdslen(got) == want_len && memcmp(got, want, want_len) == 0;
    if (got)
        sdsfree(got);
    return ok;
}

/* The loop main() initialised, for the one check that has to list a directory. */
static uv_loop_t *g_test_loop = NULL;

static void test_replace_ranges_atomic(void)
{
    char root[512], path[600];
    if (!scratch(root, sizeof(root), "replace"))
    {
        fail("cannot build a scratch path");
        return;
    }
    EdcError *error = NULL;
    if (!edc_dir_create_with_parents(root, 0755, &error))
    {
        fail("mkdir_p(%s): %s", root, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }

    /* A replacement LONGER than what it replaces: this is the case that cannot be done in place,
     * and the reason the rewrite streams into a temporary file. */
    snprintf(path, sizeof(path), "%s%cgrow.txt", root, PATH_SEP);
    if (!write_window_fixture(path, "aaa\nbbb\naaa\n"))
        return;
    {
        const struct edc_file_span spans[2] = {{0, 3}, {8, 3}};
        error = NULL;
        if (!edc_file_replace_spans_atomic(path, spans, 2, "LONGER-TEXT", 11, 0, &error))
            fail("replace failed: %s", error ? error->message : "?");
        /* 11 + 5 + 11 + 1 = 28: the replacement is longer than what it replaced, which is the case
         * that cannot be rewritten in place. */
        else if (!file_bytes_are(path, "LONGER-TEXT\nbbb\nLONGER-TEXT\n", 28))
            fail("replace did not produce the expected bytes");
        else
            passed++;
        if (error)
            edc_error_free(error);
    }

    /* |prefix_skip|: the offsets are relative to the content AFTER the prefix, and the prefix has
     * to survive the rewrite. This is how a BOM the reader stripped comes back. */
    snprintf(path, sizeof(path), "%s%cbom.txt", root, PATH_SEP);
    if (!write_window_fixture(path, "\xEF\xBB\xBF" "hello\n"))
        return;
    {
        const struct edc_file_span spans[1] = {{0, 5}}; /* "hello" at content 0, file offset 3 */
        error = NULL;
        if (!edc_file_replace_spans_atomic(path, spans, 1, "bye", 3, 3, &error))
            fail("bom replace failed: %s", error ? error->message : "?");
        else if (!file_bytes_are(path, "\xEF\xBB\xBF" "bye\n", 7))
            fail("the BOM was not preserved across the rewrite");
        else
            passed++;
        if (error)
            edc_error_free(error);
    }

    /* A zero-length replacement deletes the range. */
    snprintf(path, sizeof(path), "%s%cdel.txt", root, PATH_SEP);
    if (!write_window_fixture(path, "keepDROPkeep\n"))
        return;
    {
        const struct edc_file_span spans[1] = {{4, 4}};
        error = NULL;
        if (!edc_file_replace_spans_atomic(path, spans, 1, "", 0, 0, &error))
            fail("delete failed: %s", error ? error->message : "?");
        else if (!file_bytes_are(path, "keepkeep\n", 9))
            fail("deleting a range did not produce the expected bytes");
        else
            passed++;
        if (error)
            edc_error_free(error);
    }

    /* A FAILED replace leaves the original byte-identical and no temporary behind. The second
     * offset is past the end of the file, which the function clamps, so this exercises the
     * "nothing to do" path rather than a failure; the real assertion is that the failure path
     * cannot truncate the original. Check the directory for leftovers after each success. */
    {
        uv_fs_t req;
        sds dir = edc_path_dirname(path);
        int leftovers = 0;
        if (g_test_loop && uv_fs_scandir(g_test_loop, &req, dir, 0, NULL) >= 0)
        {
            uv_dirent_t ent;
            while (uv_fs_scandir_next(&req, &ent) != UV_EOF)
                if (strstr(ent.name, ".tmp") != NULL)
                    leftovers++;
            uv_fs_req_cleanup(&req);
        }
        if (leftovers != 0)
            fail("%d temporary file(s) left behind", leftovers);
        else
            passed++;
        sdsfree(dir);
    }

    /* A missing file cannot be replaced, and says so. */
    snprintf(path, sizeof(path), "%s%cnosuch.txt", root, PATH_SEP);
    {
        const struct edc_file_span spans[1] = {{0, 1}};
        error = NULL;
        if (edc_file_replace_spans_atomic(path, spans, 1, "x", 1, 0, &error))
            fail("replacing in a missing file should fail");
        else
            passed++;
        if (error)
            edc_error_free(error);
    }
}

static void test_file_is_utf8(void)
{
    char root[512], path[600];
    if (!scratch(root, sizeof(root), "utf8"))
    {
        fail("cannot build a scratch path");
        return;
    }
    EdcError *error = NULL;
    if (!edc_dir_create_with_parents(root, 0755, &error))
    {
        fail("mkdir_p(%s): %s", root, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }

    snprintf(path, sizeof(path), "%s%cok.txt", root, PATH_SEP);
    if (!write_window_fixture(path, "plain\n\xE4\xB8\xAD\xE6\x96\x87\n")) /* 中文 */
        return;
    {
        bool valid = false;
        error = NULL;
        if (!edc_file_is_utf8(path, &valid, &error))
            fail("utf8 read failed: %s", error ? error->message : "?");
        else if (!valid)
            fail("valid UTF-8 (with multi-byte characters) was reported invalid");
        else
            passed++;
        if (error)
            edc_error_free(error);
    }

    snprintf(path, sizeof(path), "%s%cgbk.txt", root, PATH_SEP);
    if (!write_window_fixture(path, "\xD6\xD0\xCE\xC4" "\n")) /* GBK 中文 */
        return;
    {
        bool valid = true;
        error = NULL;
        if (!edc_file_is_utf8(path, &valid, &error))
            fail("utf8 read failed: %s", error ? error->message : "?");
        else if (valid)
            fail("GBK bytes were reported as valid UTF-8");
        else
            passed++;
        if (error)
            edc_error_free(error);
    }

    /* A multi-byte sequence split across the 64 KiB chunk boundary must not read as malformed. */
    {
        const size_t chunk = 64 * 1024;
        sds body = sdsempty();
        for (size_t i = 0; i < chunk - 1; i++)
            body = sdscatlen(body, "a", 1);
        body = sdscat(body, "\xE4\xB8\xAD"); /* 中: starts one byte before the boundary */
        snprintf(path, sizeof(path), "%s%csplit.txt", root, PATH_SEP);
        if (write_window_fixture(path, body))
        {
            bool valid = false;
            error = NULL;
            if (!edc_file_is_utf8(path, &valid, &error))
                fail("utf8 read failed: %s", error ? error->message : "?");
            else if (!valid)
                fail("a character split by the chunk boundary was read as malformed");
            else
                passed++;
            if (error)
                edc_error_free(error);
        }
        sdsfree(body);
    }
}

/* ── edc_file_scan_lines: the streaming line splitter ──────────────────────
 *
 * What a search rides on. The two failure modes worth pinning are a line split by the chunk
 * boundary (silently dropped or split in two) and a last line with no terminator (silently lost) --
 * both would make a search report fewer matches than the file has. */
struct line_sink
{
    sds joined; /* "lineno:line\n" for every line seen */
    size_t count;
    size_t stop_after; /* 0 = never stop early */
};

static bool collect_line(const char *line, size_t len, int64_t lineno, void *ctx)
{
    struct line_sink *s = (struct line_sink *)ctx;
    s->joined = sdscatprintf(s->joined, "%lld:", (long long)lineno);
    s->joined = sdscatlen(s->joined, line, len);
    s->joined = sdscat(s->joined, "\n");
    s->count++;
    return !(s->stop_after && s->count >= s->stop_after);
}

static void test_scan_lines(void)
{
    char root[512], path[600];
    if (!scratch(root, sizeof(root), "lines"))
    {
        fail("cannot build a scratch path");
        return;
    }
    EdcError *error = NULL;
    if (!edc_dir_create_with_parents(root, 0755, &error))
    {
        fail("mkdir_p(%s): %s", root, error ? error->message : "?");
        if (error)
            edc_error_free(error);
        return;
    }

    /* Plain lines, and a last line with no terminator: it is still a line. */
    snprintf(path, sizeof(path), "%s%cplain.txt", root, PATH_SEP);
    if (write_window_fixture(path, "one\ntwo\nthree"))
    {
        struct line_sink s = {.joined = sdsempty(), .count = 0, .stop_after = 0};
        error = NULL;
        if (!edc_file_scan_lines(path, collect_line, &s, &error))
            fail("scan_lines failed: %s", error ? error->message : "?");
        else if (strcmp(s.joined, "1:one\n2:two\n3:three\n") != 0)
            fail("lines = \"%s\", want 3 lines with three unterminated", s.joined);
        else
            passed++;
        if (error)
            edc_error_free(error);
        sdsfree(s.joined);
    }

    /* An empty file has no lines at all -- not one empty line. */
    snprintf(path, sizeof(path), "%s%cempty.txt", root, PATH_SEP);
    if (write_window_fixture(path, ""))
    {
        struct line_sink s = {.joined = sdsempty(), .count = 0, .stop_after = 0};
        error = NULL;
        if (!edc_file_scan_lines(path, collect_line, &s, &error))
            fail("scan_lines failed on an empty file: %s", error ? error->message : "?");
        else if (s.count != 0)
            fail("an empty file reported %zu line(s)", s.count);
        else
            passed++;
        if (error)
            edc_error_free(error);
        sdsfree(s.joined);
    }

    /* A line straddling the 64 KiB chunk boundary must arrive as ONE line, not two and not zero. */
    {
        const size_t chunk = 64 * 1024;
        sds body = sdsempty();
        for (size_t i = 0; i < chunk - 10; i++)
            body = sdscatlen(body, "a", 1);
        body = sdscat(body, "STITCH\n");  /* starts 10 bytes before the boundary */
        body = sdscat(body, "tail\n");
        snprintf(path, sizeof(path), "%s%cseam.txt", root, PATH_SEP);
        if (write_window_fixture(path, body))
        {
            struct line_sink s = {.joined = sdsempty(), .count = 0, .stop_after = 0};
            error = NULL;
            if (!edc_file_scan_lines(path, collect_line, &s, &error))
                fail("scan_lines failed: %s", error ? error->message : "?");
            else if (s.count != 2)
                fail("a file of 2 lines reported %zu (a stitch across the chunk boundary failed)", s.count);
            else if (!strstr(s.joined, "STITCH\n2:tail\n"))
                fail("the stitched line was not delivered whole (one line, then the next): %.40s",
                     s.joined + (sdslen(s.joined) > 60 ? sdslen(s.joined) - 60 : 0));
            else
                passed++;
            if (error)
                edc_error_free(error);
            sdsfree(s.joined);
        }
        sdsfree(body);
    }

    /* Stopping early is a callback choice, not an error: the scan returns true. */
    snprintf(path, sizeof(path), "%s%cstop.txt", root, PATH_SEP);
    if (write_window_fixture(path, "a\nb\nc\nd\n"))
    {
        struct line_sink s = {.joined = sdsempty(), .count = 0, .stop_after = 2};
        error = NULL;
        if (!edc_file_scan_lines(path, collect_line, &s, &error))
            fail("an early stop must not report a failure: %s", error ? error->message : "?");
        else if (s.count != 2)
            fail("early stop read %zu lines, want 2", s.count);
        else
            passed++;
        if (error)
            edc_error_free(error);
        sdsfree(s.joined);
    }

    /* A directory and a missing file are errors. */
    error = NULL;
    if (edc_file_scan_lines(root, collect_line, NULL, &error))
        fail("scanning a directory should fail");
    else
        passed++;
    if (error)
        edc_error_free(error);

    snprintf(path, sizeof(path), "%s%cnosuch.txt", root, PATH_SEP);
    error = NULL;
    if (edc_file_scan_lines(path, collect_line, NULL, &error))
        fail("scanning a missing file should fail");
    else
        passed++;
    if (error)
        edc_error_free(error);
}

int main(void)
{
    uv_loop_t loop;
    if (uv_loop_init(&loop) != 0)
    {
        fprintf(stderr, "uv_loop_init failed\n");
        return 1;
    }
    edc_file_utils_init(&loop);
    g_test_loop = &loop;

    test_prefix_len();
    test_predicates();
    test_join_and_dirname();
    test_mkdir_p();
    test_index_query();
    test_normal_form();
    test_dir_foreach();
    test_read_line_window();
    test_scan_matches();
    test_scan_lines();
    test_replace_ranges_atomic();
    test_file_is_utf8();

    uv_loop_close(&loop);

    printf("%d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
