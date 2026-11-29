#ifndef EDC_EXECUTOR_H
#define EDC_EXECUTOR_H

#include "edc_config.h"
#include "edc_task.h"
#include "sds.h"
#include "cJSON.h"
#include <stdbool.h>
#include <stdint.h>

/* A stateless advance function: given an event, decide the next step and start its I/O.
 * The scheduler owns everything BETWEEN tasks (readiness, the DAG, resources); the executor
 * owns everything WITHIN one. It keeps nothing between calls -- phase, tool ledger, output and
 * budget live on the task, which is what makes a resume possible.
 * Outward is a call (ops), inward is an event; it knows neither the llm nor the toolbox actor. */
struct edc_executor;

/* Each event kind: START drives a task from its current state (the only entry); EXEC_DONE is
 * an LLM response; TOOL_STARTED / TOOL_DONE track the tool chain; SIGNAL is cancel/interrupt. */
typedef enum
{
    EDC_EVENT_START,
    EDC_EVENT_EXEC_DONE,
    EDC_EVENT_TOOL_STARTED,
    EDC_EVENT_TOOL_DONE,
    EDC_EVENT_SIGNAL,
} edc_event_kind;

/* Normalized stop reason, not the actor's own enum. */
typedef enum
{
    EDC_REASON_STOP = 0,          /* finished normally */
    EDC_REASON_TOOL_CALL,         /* wants to call tools */
    EDC_REASON_OTHER,             /* sensitive / network / unknown */
    EDC_REASON_LENGTH,            /* cut off at max_tokens */
    EDC_REASON_CONTEXT_EXCEEDED,  /* the provider names the window as the reason */
} edc_reason;

/* Normalized tool call for ledger registration. All fields are BORROWED and valid only
 * during the advance; args is deep-copied when added to the ledger. */
struct edc_tool_call
{
    const char *id;
    const char *name;
    cJSON *args;
};

/* START carries no payload: the task's own state (dangling tool response, PENDING ledger,
 * active turn) answers what comes next. The between-tasks check is the scheduler's gate. */
/* Built on the stack by the caller; |msg| and |tool_calls_raw| are CONSUMED by advance, which
 * sets them to NULL on hand-off. |reason| uses edc_reason, not the actor's enum. */
struct edc_event_exec
{
    bool failed;
    const char *error_message;
    int http_status; /* 0 when there was none: the classifier needs it to keep 429 apart from 400 */
    edc_reason reason;
    sds content;         /* final text, may be NULL */
    cJSON *msg;          /* assistant message; ownership moves into the turn */
    /* This round's tool calls, passed straight to dispatch_tools as an opaque payload
     * (ownership moves with the dispatch), plus a normalized view for the ledger. */
    void *tool_calls_raw;
    const struct edc_tool_call *calls;
    int n_calls;
    /* Every path (error / tool_calls / stop / unknown) counts these. */
    int prompt_tokens;
    int completion_tokens;
    int total_tokens;
    int cached_tokens;
};

struct edc_event_tool_done
{
    const char *call_id;
    const char *name;
    sds result;
    bool has_next;
};

/* A signal is an event too: it changes task state directly, and a late completion -- a tool
 * or an LLM reply that lands afterwards -- must stay harmless. */
struct edc_event_signal
{
    edc_task_signal sig;
};

struct edc_event
{
    edc_event_kind kind;
    const char *request_id;
    union
    {
        struct edc_event_exec exec;
        const char *call_id;
        struct edc_event_tool_done tool_done;
        struct edc_event_signal signal;
    } as;
};

typedef enum
{
    EDC_STEP_BLOCKED, /* dispatched or waiting: LLM running / tool running / deps */
    EDC_STEP_DONE,    /* this stage finished (task COMPLETED) */
    EDC_STEP_ERROR,   /* failed (task ERROR) */
} edc_step_outcome;

/* A summary of what ALREADY happened, not a list of commands: starting the next I/O is the
 * executor's own job; telling the world is the scheduler's. */
struct edc_advance_result
{
    edc_step_outcome outcome;

    /* Step or life changed during this advance (snapshotted at entry, compared at exit, so it
     * covers signals too). */
    bool changed;

    /* This advance DECIDED the task ends. Given by the branch explicitly, not derived from
     * `changed`: the move may be rejected while the decision still stands. */
    bool settled;

    /* Text to deliver, borrowed for as long as it takes the caller to handle this result;
     * NULL when there is nothing. */
    const char *notice;

    /* A second thing to say about an advance that ended WELL (today: the provider accepted a
     * request that was already over the model's window). A value, not a pointer, because it is
     * built in the executor's frame; empty string = nothing to say. */
    char warning[256];
};

/* Outbound ops (kernel -> world). |ctx| is always the scheduler, passed through.
 *
 * The admission test for belonging here is responsibility, not location: does it START the
 * next I/O? Reporting outward and driving the state machine do not, which is why send_reply
 * is not in this struct although it sits in the same package.
 *
 * send_llm returns whether the request was really sent: an uninstalled port yields false, so
 * "cannot make progress" is a fact the executor can see rather than a phantom task.
 * redispatch_tools replays the PENDING chain from the ledger (START's resume branch) and
 * returns how many requests it posted; <= 0 fails that branch. */
struct edc_executor_ops
{
    bool (*send_llm)(void *ctx, struct edc_task *task, void *request_id);

    void (*dispatch_tools)(void *ctx, struct edc_task *task, void *tool_calls, void *request_id);

    int (*redispatch_tools)(void *ctx, struct edc_task *task, void *request_id);
};

/* Boundary adapters: actor payloads (llm response, toolbox request, tool emit) are understood
 * only here, so the scheduler need not include the actor headers. Payloads travel as void *. */
struct edc_advance_result edc_executor_advance_llm_resp(struct edc_executor *ex, struct edc_task *task,                                                       void *request_id, void *resp);

struct edc_advance_result edc_executor_advance_tool_resp(struct edc_executor *ex, struct edc_task *task,
                                                         void *request_id, void *req);

/* Display fields of TOOL_EMIT, extracted here so "should it be shown" stays in the scheduler
 * while the struct knowledge stays here. */
struct edc_tool_emit_view
{
    const char *header;
    const char *content;
    edc_render_pref_t render_pref;
    const char *highlight_lang;
};
bool edc_executor_view_tool_emit(void *emit_msg, struct edc_tool_emit_view *out);

struct edc_executor
{
    const struct edc_executor_ops *ops;
    void *ctx;
    const struct edc_config *config; /* read-only, not owned (the app owns it) */
};

void edc_executor_init(struct edc_executor *ex, const struct edc_executor_ops *ops, void *ctx,
                       const struct edc_config *config);

/* The task must already be resolved and not cancelled (that check is the scheduler's), and
 * for START the scheduler must also have passed the between-tasks gate. |ev| is non-const:
 * the ownership of msg / tool_calls_raw moves and advance NULLs them out. The caller must hand
 * the result to the policy point. */
struct edc_advance_result edc_executor_advance(struct edc_executor *ex, struct edc_task *task, struct edc_event *ev);

#endif
