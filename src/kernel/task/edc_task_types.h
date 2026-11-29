#ifndef __EDC_TASK_TYPES_H__
#define __EDC_TASK_TYPES_H__

/* Dependency kinds. Kept in common/ (not edc_task.h) to avoid a shell <-> app cycle. */
typedef enum
{
    /* Wait, then inject the source's output into this task. Source cancelled -> this one is
     * cancelled too: the dependency is unsatisfiable. */
    TASK_DEP_JOIN,
    /* Wait, no injection, and the source's failure takes this task down. That is what `&&` will
     * mean; `;` no longer does (it is a BARRIER). Only a pre-change state file and a future `&&`
     * reach it -- never use it to order a group's queue. */
    TASK_DEP_SEQUENCE,
    /* An ORDER constraint only: wait, then release however the source ended. Never created by a
     * user command -- three runtime producers: a maintenance round, the group queue, and `;`.
     * Ordered, not joined: nothing is injected either way. */
    TASK_DEP_BARRIER,
    /* `||`: wait, then run only if the source did NOT succeed. A source that completed means this
     * branch is not taken -- cancelled as SKIPPED, not resumable. */
    TASK_DEP_UNLESS,
    /* The group-fold barrier. Unlike BARRIER, a FAILED source does NOT release the target: the
     * group stays frozen until a retry fold rebinds the waiting edges
     * (edc_task_rebind_fold_holds). Only the fold path produces it. */
    TASK_DEP_FOLD_HOLD,
} edc_task_dep_type;

/* WHY a task is over. `life` gives the coarse bucket; this gives the fact those buckets cannot
 * carry -- CANCELLED is "the user stopped it" OR "a `||` branch was skipped" OR "a dependency was
 * cancelled", and ERROR is "it failed" OR "a dependency never produced".
 * Invariant: END_NONE exactly while the task can still move on its own (ALIVE), and for a
 * COMPLETED one. Every move back to ALIVE clears it, so resume wipes the slate for free.
 * Lives here because the shell's command layer names it in a signature (the shell<->app seam). */
typedef enum
{
    EDC_END_NONE = 0,     /* not over, or over by SUCCESS */
    EDC_END_INTERRUPTED,  /* the process went down underneath it */
    EDC_END_STOPPED,      /* a stop signal: /task stop, or an inbound signal event */
    EDC_END_FAILED,       /* it failed by itself (LLM / tool / io) */
    EDC_END_BLOCKED,      /* a dependency ended without producing, so it was cascaded */
    EDC_END_SKIPPED,      /* `||` INVERSE: the source succeeded, this branch is not taken */
} edc_task_end;

/* WHY a FAILED task failed, when that is knowable (only meaningful with EDC_END_FAILED), so a
 * resume can say "this will probably fail the same way" instead of looking like a fresh start.
 * Mirrors edc_llm_error_kind.h through a small mapping, and stays a separate enum so the task
 * layer never depends on the LLM package. */
typedef enum
{
    EDC_FAIL_NONE = 0,         /* not a failure, or not classified, or not a model failure */
    EDC_FAIL_AUTH,             /* missing/bad key, or not entitled to the model */
    EDC_FAIL_CONTEXT_OVERFLOW, /* the request did not fit the model's window */
    EDC_FAIL_RATE_LIMIT,       /* throttled: retrying later can work */
    EDC_FAIL_TRANSPORT,        /* no HTTP response at all: DNS/TCP/TLS/timeout */
    EDC_FAIL_OTHER,            /* anything else the provider said */
} edc_task_fail;

extern const char *edc_task_dep_type_name(edc_task_dep_type type);
extern edc_task_dep_type edc_task_classify_dep_type(const char *name);
extern const char *edc_task_fail_name(edc_task_fail fail);
extern edc_task_fail edc_task_classify_fail(const char *name);

#endif
