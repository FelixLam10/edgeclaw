#ifndef __BC_CONTEXT_H__
#define __BC_CONTEXT_H__

#include "edc_config.h"
#include "sds.h"
#include <stdint.h>
#include <cJSON.h>

struct edc_task;
struct edc_task_group;

/* |workdir| is the session's bound working directory (absolute), used as the identity's "## Current
 * Running Directory"; NULL/empty falls back to the process cwd. Returns a new sds. */
extern sds edc_context_build_system_prompt(struct edc_config *conf, const char *workdir);

typedef sds (*EdcToolSectionFn)(void *ctx);
/* The tool section comes from the registry, which this package must not depend on (//src/toolbox
 * depends on //src/kernel; the reverse would be a cycle), so the assembly root installs a provider
 * once. NULL provider = no tool section (tests, headless builds); it returns an owned sds. */
extern void edc_context_set_tool_section_provider(EdcToolSectionFn fn, void *ctx);

/* A fresh role=system message for the END of the request's list, so head-injected todo state is not
 * forgotten in a long context. The caller applies the throttle (EDC_TODO_SYNC_REMIND_GAP requests
 * without a todowrite) and frees the object. NULL when |task| is NULL. Reads task->todos only. */
extern cJSON *edc_context_make_todo_reminder(struct edc_task *task);

/* Appends this request's system part to |msgs| and returns the count appended. Only session-level
 * identity/memory goes here -- todo guidance always goes to the tail. A group with history attaches
 * history[0] by reference; otherwise the prompt is built and handed back through |out_pristine|. */
extern int edc_context_append_system_part(cJSON *msgs, struct edc_config *conf, struct edc_task_group *group,
                                          const char *workdir, sds *out_pristine);

/* The single render source for todos, shared by the todowrite tool and the tail reminder so their
 * output is byte-identical. render_body: plain "- [ ]/- [x]" rows, no wrapper or guidance. */
extern sds edc_context_render_todo_body(cJSON *items, int *out_completed);
extern sds edc_context_render_todo_reminder(cJSON *items);

/* The group's current context size: an anchor (the last response's provider count, if newer than
 * the last fold and with position info) plus the estimate of what was appended since; with no
 * usable anchor, an estimate from scratch. |out_estimated| is false only when the figure is pure
 * provider truth -- an estimate must not pass for a measurement. */
extern int64_t edc_context_group_ctx_tokens(struct edc_task_group *group, bool *out_estimated);

#endif
