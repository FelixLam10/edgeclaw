#ifndef __EDC_MCP_CLIENT_H__
#define __EDC_MCP_CLIENT_H__

#include "sds.h"
#include <cJSON.h>
#include <stdbool.h>
#include <stdint.h>

struct edc_mcp_transport;
struct edc_mcp_client;

/* State machine for one MCP server, transport-agnostic. Everything here runs on the runner
 * thread; the transport guarantees replies arrive there. */
enum edc_mcp_client_state
{
    EDC_MCP_CLIENT_DISCONNECTED = 0,
    EDC_MCP_CLIENT_INITIALIZING,
    EDC_MCP_CLIENT_READY,
    EDC_MCP_CLIENT_FAILED
};

/* A tool the server advertised, as returned to the registry. */
struct edc_mcp_tool_def
{
    sds name;           /* server-side tool name (before mcp__ prefix) */
    sds description;    /* sanitised */
    cJSON *input_schema; /* owned copy of the raw JSON Schema */
};

/* A snapshot of the server's tool list: an owned array of edc_mcp_tool_def. */
struct edc_mcp_tool_list
{
    struct edc_mcp_tool_def *tools;
    int count;
};

/* Called on the runner thread when tools/list completes (initial or a change). |list| is owned
 * by the caller of this callback (it stays valid until the callback returns). */
typedef void (*edc_mcp_tools_fn)(void *ctx, struct edc_mcp_client *client, struct edc_mcp_tool_list *list);

/* Called on the runner thread when a tools/call reply arrives. |result| is the CallToolResult
 * (borrowed), |error| is non-NULL on failure. */
typedef void (*edc_mcp_call_fn)(void *ctx, int64_t id, cJSON *result, const char *error);

/* Called on the runner thread when the transport loses the connection. The owner (registry)
 * decides whether/when to reconnect. */
typedef void (*edc_mcp_disconnected_fn)(void *ctx, const char *reason);

/* Construct around an already-created transport. The client installs itself as the transport's
 * reply/notify target; |ctx|/callbacks are for the registry. */
extern struct edc_mcp_client *edc_mcp_client_new(struct edc_mcp_transport *transport, const char *protocol_version,
                                                 edc_mcp_tools_fn tools_fn, edc_mcp_call_fn call_fn, void *ctx);
extern void edc_mcp_client_free(struct edc_mcp_client *c); /* does NOT free the transport */

/* Start the handshake: initialize -> initialized -> tools/list. Idempotent. */
extern void edc_mcp_client_start(struct edc_mcp_client *c);

/* Issue a tools/call. |id| is caller-chosen; the result is delivered to call_fn. */
extern void edc_mcp_client_call(struct edc_mcp_client *c, int64_t id, const char *name, cJSON *arguments);

/* Cancel an in-flight request by id: drop its local pending, ask the transport to cancel it,
 * and send the server a notifications/cancelled. The late reply (if any) is ignored. */
extern void edc_mcp_client_cancel(struct edc_mcp_client *c, int64_t id);

/* Re-run tools/list (used on list_changed and periodic refresh). */
extern void edc_mcp_client_refresh_tools(struct edc_mcp_client *c);

extern enum edc_mcp_client_state edc_mcp_client_state(struct edc_mcp_client *c);

/* Install the disconnect callback (optional). Called when the transport reports a lost
 * connection; the client is left in FAILED state with its pending requests dropped. */
extern void edc_mcp_client_set_disconnect_cb(struct edc_mcp_client *c, edc_mcp_disconnected_fn fn, void *ctx);

/* Test seam: fire one periodic-refresh tick immediately (production waits 60s). */
extern void edc_mcp_client_refresh_tick_for_test(struct edc_mcp_client *c);

/* Free a tool list returned to the tools callback. */
extern void edc_mcp_tool_list_free(struct edc_mcp_tool_list *list);

#endif /* __EDC_MCP_CLIENT_H__ */
