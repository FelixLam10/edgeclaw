#ifndef __BC_TURN_H__
#define __BC_TURN_H__
#include "edc_containers.h"
#include "edc_msg_part.h"
#include "sds.h"
#include <cJSON.h>
#include <stdbool.h>
#include <stdint.h>

/* A turn is METADATA: the messages are rows in <workspace>/edgeclaw.db and the store is the only
 * copy. A turn carries the key (task_id, turn_ord) plus the three numbers the runtime needs to
 * answer without reading rows.
 *
 * Consequence: a message you read is a COPY you own (cJSON_Delete it). Never keep a pointer to
 * one thinking it is shared -- the old code handed out borrowed pointers from a queue that no
 * longer exists. */
struct edc_turn
{
    int64_t task_id;   /* with turn_ord this is the storage key */
    int64_t session_id;
    int64_t group_id;  /* the ancestors a message row needs (FK chain); a number, like task_id */
    /* Position in the owner's turn sequence: committed turns take their index in task->turns,
     * the in-flight one takes the tail. Assigned once (edc_task_new_active_turn / edc_turn_new_for)
     * and never changed -- the rows are keyed by it. */
    int turn_ord;
    int msg_count;      /* mirrors turns.msg_count (authoritative across a restart); kept in step so counting costs no query */
    /* Leading messages the group memory already covers (L1). Request assembly and the group
     * history both start after them; set at fold landing. 0 = nothing folded. */
    int folded_prefix;
    /* Leading messages that have entered the session memory (L2), by any path. A pure extraction
     * watermark: it NEVER participates in assembly, group history or the fold corpus.
     * Invariant: folded_prefix <= memo_prefix <= msg_count, and every writer only raises it. */
    int memo_prefix;
};

/* No storage key yet: call edc_turn_set_key() before adding any message. */
extern struct edc_turn *edc_turn_new();
extern struct edc_turn *edc_turn_new_for(int64_t session_id, int64_t group_id,
                                         int64_t task_id, int turn_ord);
/* Only for turns built before their position is known (fork snapshots). */
extern void edc_turn_set_key(struct edc_turn *turn, int64_t session_id, int64_t group_id,
                             int64_t task_id, int turn_ord);

extern void edc_turn_free(struct edc_turn *turn);

/* Takes ownership; cleans UTF-8 and fills ts/id/render, then writes the row. False when the store
 * is not open -- the message is STILL consumed, and the caller must not assume it landed. */
extern bool edc_turn_add_message(struct edc_turn *turn, cJSON *msg);
extern bool edc_turn_add_user_message(struct edc_turn *turn, const char *content);
extern bool edc_turn_add_extra_message(struct edc_turn *turn, int role, bool synthetic,
                                       const char *content);
extern bool edc_turn_add_assistant_message(struct edc_turn *turn, cJSON *msg);
extern bool edc_turn_add_tool_message(struct edc_turn *turn, const char *tool_call_id, const char *name,
                                      const char *content);
extern bool edc_turn_add_assistant_tool_call(struct edc_turn *turn, const char *call_id, const char *name,
                                             cJSON *args);

/* 0-based; a fresh object the CALLER owns, or NULL past the end. edc_turn_msgs: [from, to) in one
 * query, |to| < 0 = to the end -- a query result, not a cache, so it must not outlive the work
 * that needed it. */
extern cJSON *edc_turn_msg_at(const struct edc_turn *turn, int idx);
extern cJSON *edc_turn_msgs(const struct edc_turn *turn, int from, int to);
extern int64_t edc_turn_tokens_from(const struct edc_turn *turn, int from);

/* "<ts> <role>: <content>" plus one " -> call <name>(<arguments>)" line per assistant tool_call,
 * for the fold corpus / extraction material: the arguments are knowledge the content alone lacks.
 * Returns a fresh sds (caller frees). */
extern sds edc_turn_render_message(const cJSON *msg);
#endif
