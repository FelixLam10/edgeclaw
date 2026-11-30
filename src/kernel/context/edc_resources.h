#ifndef __EDC_RESOURCES_H__
#define __EDC_RESOURCES_H__

#include "sds.h"
#include "utarray.h"
#include <stdbool.h>

struct edc_config;

/* Where prompt templates and skills may come from. Order is precedence: the first root with a given
 * name wins -- project (walking up from the session's bound dir, nearest first) -> ours (the
 * workspace) -> user (~/.claude, ~/.agents, ...). Project roots are ON by default;
 * config.json's load_project_resources=false turns them off.
 *
 * A root has no "dialect": one expander reads every root, so a placeholder's meaning never depends
 * on where the file lives. Only the layouts that exist are used (prompts/, command(s)/, skill(s)/). */
struct edc_resource_dir
{
    sds path;
};

/* |workdir| is the SESSION's bound directory (project roots are found by walking up from it, since
 * a session is about that directory, not about where the process runs); NULL/"" = the process cwd.
 * Never NULL -- an empty array when nothing exists. */
UT_array *edc_resource_dirs(const struct edc_config *conf, const char *workdir);
void edc_resource_dirs_free(UT_array *dirs);

#endif
