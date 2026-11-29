#ifndef EDC_FILE_UTILS_H
#define EDC_FILE_UTILS_H

#include "edc_error.h"
#include "sds.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <uv.h>

void edc_file_utils_init(uv_loop_t *loop);

sds edc_file_read(const char *path, EdcError **error);

/* Read a file the model or the user picked, with a byte ceiling checked BEFORE allocating.
 * A file over |max_bytes| (0 = no ceiling) is refused with its real size in the message, so the
 * caller can say "too big, use offset/limit". |out_size| (optional) always receives the size
 * when it could be determined, refused calls included. */
sds edc_file_read_capped(const char *path, size_t max_bytes, size_t *out_size, EdcError **error);
bool edc_file_write(const char *path, const char *content, ssize_t len, EdcError **error);

/* Read lines [|offset|, |offset| + |limit|) from |path| without holding the file in memory.
 *
 * The counterpart of edc_file_read_capped() for a file too big to allocate: the window is the
 * only thing that costs memory. That is what lets a reader page a file of any size instead of
 * refusing it -- a refusal is what pushes a caller to a shell command, where the read stops
 * being recorded anywhere.
 *
 * |offset| is 1-based (clamped to 1). |limit| <= 0 means "no line ceiling", still bounded by
 * |max_bytes|. The window is cut
 *   - at a line boundary when the NEXT whole line would pass |max_bytes|, or
 *   - inside the first line when that single line alone exceeds |max_bytes|, which is reported
 *     through |out_line_cut| so the caller can say so rather than pretend the line ended there.
 *
 * One sequential pass. |out_taken| (optional) receives the number of lines the window holds,
 * which the caller cannot always recover from the bytes (a cut line, a file ending without a
 * newline). A trailing newline does not open an extra line; an empty file has 0 lines.
 *
 * |want_total| decides whether the pass reaches the end of the file:
 *   - true: it counts every line, so |out_total| is exact -- and reading a 10 GB file costs a
 *     10 GB scan, which is the price of being able to say "of N";
 *   - false: it stops as soon as the window is complete, so a page costs one window plus at most
 *     one chunk. |out_total| is then -1 unless the file ended inside the window, and |out_at_eof|
 *     says which. This is what a pager wants: "more lines follow" is answerable without knowing
 *     how many.
 * Returns the window's bytes (caller frees), or NULL with |error| set. */
sds edc_file_read_line_window(const char *path, int64_t offset, int64_t limit, size_t max_bytes,
                              int64_t *out_taken, int64_t *out_total, bool *out_line_cut, bool want_total,
                              bool *out_at_eof, EdcError **error);

/* One occurrence of a needle, as the streaming scanner reports it. */
struct edc_file_match
{
    uint64_t offset; /* 0-based byte offset of the first byte */
    int64_t line;    /* 1-based line the match starts on */
};

/* Find every non-overlapping occurrence of |needle| in |path|, leftmost first, in one sequential
 * pass over 64 KiB chunks -- the same seam trick as edc_file_read_line_window(): the bytes at a
 * chunk boundary are re-examined from the previous chunk's tail, so a needle spanning one is still
 * found. Memory is O(matches), never O(file).
 *
 * |max_matches| caps the collection (0 = no cap); hitting it is reported as a failure rather than
 * a silent truncation, because a truncated list would make "appears N times" a lie. |needle_len|
 * 0 matches nothing, which keeps a caller's empty needle from scanning forever.
 * |*out| is malloc'd and freed with free(); |*out_count| counts it. */
bool edc_file_scan_matches(const char *path, const char *needle, size_t needle_len, size_t max_matches,
                           struct edc_file_match **out, size_t *out_count, EdcError **error);

/* Receives one line, WITHOUT its terminator and WITHOUT stripping a trailing '\r' (that is the
 * caller's business, since only the caller knows whether it cares). |len| is authoritative; |line|
 * is also NUL-terminated for callers that want a C string, but a binary file's line can contain a
 * NUL of its own, so |len| wins. |lineno| is 1-based. Return false to stop the scan.
 *
 * |line| is only valid for the duration of the call. */
typedef bool (*edc_file_line_fn)(const char *line, size_t len, int64_t lineno, void *ctx);

/* Feed every line of |path| to |on_line| in one sequential pass over 64 KiB chunks.
 *
 * One line at a time is buffered, so memory is O(the longest line) rather than O(the file) -- which
 * is what lets a search cover a file of any size. A line split by a chunk boundary is joined before
 * the callback sees it. A file whose last line has no terminator still reports that line, and an
 * empty file reports nothing.
 *
 * Returns false only when the file could not be read; a callback that stops early is not an error. */
bool edc_file_scan_lines(const char *path, edc_file_line_fn on_line, void *ctx, EdcError **error);

/* Read at most |cap| bytes starting at |offset| (0-based). For a bounded context preview: reading
 * a whole file to quote 25 bytes around a match is what forced edit_file to hold it all. Returns
 * an empty sds at EOF, or NULL with |error| set. */
sds edc_file_read_range(const char *path, uint64_t offset, size_t cap, EdcError **error);

/* A region to replace, in bytes, relative to the content the caller matched against. */
struct edc_file_span
{
    uint64_t offset;
    uint64_t len;
};

/* Replace each span with |replacement|, atomically.
 *
 * |spans| must be sorted and non-overlapping. Their lengths may differ: an editor that deletes a
 * match and the newline after it needs one byte more than the match itself.
 *
 * The work streams into a temporary file beside the original, which is then renamed over it, so:
 *   - memory is O(1) in the file's size, whatever the replacement's length;
 *   - the original is never truncated in place -- an error or a crash mid-way leaves it exactly as
 *     it was (the temporary is removed), where in-place rewriting left half a file.
 *
 * |prefix_skip| is how many leading bytes of the file the spans do NOT cover, copied through
 * verbatim. The temporary sits in the same directory so the rename stays inside one filesystem, and
 * it takes the original's mode. */
bool edc_file_replace_spans_atomic(const char *path, const struct edc_file_span *spans, size_t n,
                                   const char *replacement, size_t replacement_len, uint64_t prefix_skip,
                                   EdcError **error);

/* TRUE when every byte of |path| is part of a well-formed UTF-8 sequence, checked in one streaming
 * pass. |*out_valid| is set whenever the file could be read; the return value reports the read. */
bool edc_file_is_utf8(const char *path, bool *out_valid, EdcError **error);

/* Restrict |path| to its owner: 0700 for a directory, 0600 for a regular file.
 *
 * Used for the app's own state -- the workspace it keeps (which holds the transcripts and
 * the session database), the home it lives in, and the files that name or hold secrets.
 * A directory's mode is the cheap half of that: traversal needs the x bit, so 0700 on the
 * workspace makes everything inside unreachable to another local user no matter what each
 * file's own mode says.
 *
 * Applies to an EXISTING path too -- that is the point. edc_dir_create_with_parents() only
 * sets a mode on the directories it creates, so a directory whose mode was widened (by
 * hand, or by a restore that did not preserve it) has to be re-asserted on each start.
 *
 * Returns true when the path is already tight or was tightened; false when chmod failed
 * (the caller decides whether that is worth a warning). Always true on Windows, where the
 * mode bits are not the mechanism -- there are no ACLs to set here, and pretending to have
 * restricted something would be worse than doing nothing. */
bool edc_file_restrict_owner(const char *path);

/* Replace |dst| with |src| (both paths), atomically where the platform allows it.
 *
 * POSIX rename() replaces an existing destination; the Windows CRT rename() does
 * NOT -- it fails with EEXIST -- so the "write .tmp, then rename" pattern silently
 * kept the FIRST version of every state file on Windows (session.json, sessions
 * index, sequence watermarks). This wrapper uses MoveFileExW with REPLACE_EXISTING
 * on Windows and rename() elsewhere. Returns false with *error set on failure. */

/* Symlink-safe variants for writers whose target path is derived from a
 * directory the sandboxed model can write to (workspace, session dirs, ...).
 * They refuse to operate when:
 *   - the final path component is a symlink (so a planted symlink such as
 *     workspace/jobs.json -> ~/.edgeclaw/config.json cannot redirect the write);
 *   - |root| is non-NULL and the resolved parent directory is not inside it
 *     (so a symlinked intermediate directory cannot escape either).
 * edc_file_fopen_safe() returns NULL with errno set on refusal. */
FILE *edc_file_fopen_safe(const char *path, const char *mode, const char *root);
bool edc_file_write_safe(const char *path, const char *content, ssize_t len, const char *root, EdcError **error);

/* Reading a path the model can influence lives in edc_path_guard.h (edc_path_guard_read):
 * it is the one place that owns the symlink / hardlink / containment / deny rules. */


bool edc_file_exists(const char *path);
bool edc_file_is_dir(const char *path);
bool edc_file_is_regular(const char *path);

bool edc_dir_create_with_parents(const char *path, int mode, EdcError **error);

/* Visit every entry of |path| except "." and ".." -- they name the directory itself and
 * its parent, no caller ever wanted them, and three of them filtered them out with their
 * own copy of the test. |name| is an entry name, not a path: join it with edc_path_join().
 * |type| is one of the UV_DIRENT_* values (UNKNOWN when the platform does not say). */
typedef void (*edc_dir_entry_cb)(const char *name, int type, void *userdata);
bool edc_dir_foreach(const char *path, edc_dir_entry_cb cb, void *userdata, EdcError **error);

sds edc_path_join(const char *first, ...);
sds edc_path_dirname(const char *path);

sds edc_cwd(void);
sds edc_homedir(void);
sds edc_os_name(void);

#endif
