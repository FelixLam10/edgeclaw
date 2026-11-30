#ifndef __EDC_PROMPTS_H__
#define __EDC_PROMPTS_H__

#include "sds.h"
#include "utarray.h"
#include <stdbool.h>

struct edc_config;

/* Prompt library: `<workspace>/prompts/<name>.md`. A template is reusable TEXT, not a command -- it
 * is reachable only as the ARGUMENT of the single `/prompt` built-in, so user content can never
 * occupy a name in the command namespace.
 *
 * A body keeps `$1`..`$N` / `$ARGUMENTS` AS WRITTEN; `{{…}}` is NOT a task reference here (that
 * belongs to the input layer), so a `{{1}}` in a body is plain text. */
struct edc_prompt
{
    sds name; /* the file's base name, without .md */
    sds description;
    sds argument_hint;
    sds body;
    sds source;
    /* Same-named templates this one SHADOWED, NULL-terminated, recorded so the collision is
     * REPORTED rather than swallowed. NULL when nothing collided. */
    sds *shadowed;
};

void edc_prompt_free(struct edc_prompt *prompt);

/* NULL when there is no readable `<dir>/<name>.md`, the front matter is malformed, or the body is
 * empty. |name| must be a bare file name (empty, dot-prefixed or containing anything outside
 * [A-Za-z0-9._-] is refused), so `/prompt ../../etc/passwd` cannot leave |dir|. */
struct edc_prompt *edc_prompt_load(const char *dir, const char *name, const struct edc_config *conf);

UT_array *edc_prompts_list(const char *dir, const struct edc_config *conf);

struct edc_prompt *edc_prompt_load_roots(const UT_array *roots, const char *name, const struct edc_config *conf);
UT_array *edc_prompts_list_roots(const UT_array *roots, const struct edc_config *conf);

void edc_prompt_args_free(sds *args, int count);

/* Forms: {{1}}..{{N}} one positional (multi-digit ok), {{@}} all arguments, {{N:-D}} positional or
 * default, {{@:-D}} all or default, {{@:N}} from N on, {{@:N:L}} L from N on. A missing positional
 * yields the EMPTY STRING, never a literal. An unrecognised `{{` is copied verbatim, and so is every
 * `$` -- this layer never reads `$`, so nothing it emits can be taken for its own placeholder. */
sds edc_prompt_expand(const struct edc_prompt *prompt, sds *args, int argc);

#endif
