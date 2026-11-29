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
