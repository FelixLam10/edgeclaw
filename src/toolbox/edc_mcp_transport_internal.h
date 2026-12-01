#ifndef __EDC_MCP_TRANSPORT_INTERNAL_H__
#define __EDC_MCP_TRANSPORT_INTERNAL_H__

/* Internal bridge plumbing shared by the HTTP and stdio transport implementations. Not part of
 * the public transport API; only edc_mcp_transport_{http,stdio}.c and the base include this. */

#include "edc_mcp_transport.h"
#include "uv.h"

struct edc_mcp_transport;

/* These hooks are filled by each subclass before it returns its transport to the caller. */
typedef void (*mcp_transport_send_fn)(struct edc_mcp_transport *t, const char *frame);
typedef void (*mcp_transport_cancel_fn)(struct edc_mcp_transport *t, int64_t id);
typedef void (*mcp_transport_close_fn)(struct edc_mcp_transport *t);

/* Construct the shared bridge on the runner loop. reply_fn/notify_fn fire on that loop. */
extern struct edc_mcp_transport *edc_mcp_transport_base_new(uv_loop_t *loop, edc_mcp_reply_fn reply_fn,
                                                            edc_mcp_notify_fn notify_fn, void *ctx);

/* Wire the subclass hooks and opaque impl. Called once right after base_new. */
extern void edc_mcp_transport_set_impl(struct edc_mcp_transport *t, void *impl, mcp_transport_send_fn send_fn,
                                       mcp_transport_cancel_fn cancel_fn, mcp_transport_close_fn close_fn);

/* Thread-safe: enqueue a completed reply/notification and signal the runner loop. Takes
 * ownership of |reply| on success. Called from the network thread (HTTP) or runner (stdio). */
extern bool edc_mcp_transport_enqueue_reply(struct edc_mcp_transport *t, struct edc_mcp_reply *reply);
extern bool edc_mcp_transport_enqueue_notify(struct edc_mcp_transport *t, const char *method, cJSON *params);
extern bool edc_mcp_transport_enqueue_disconnect(struct edc_mcp_transport *t, const char *reason);

/* Tear down the shared bridge (calls close_fn, drains queues, closes the async handle). The
 * transport memory is freed in the async close callback -- do not touch t after calling this. */
extern void edc_mcp_transport_base_free(struct edc_mcp_transport *t);
extern void edc_mcp_reply_free(struct edc_mcp_reply *reply);

/* Access the subclass impl pointer (for the subclass hooks). */
extern void *edc_mcp_transport_impl(struct edc_mcp_transport *t);

#endif /* __EDC_MCP_TRANSPORT_INTERNAL_H__ */
