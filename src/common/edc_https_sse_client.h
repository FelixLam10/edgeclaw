#ifndef __EDC_HTTPS_SSE_CLIENT_H__
#define __EDC_HTTPS_SSE_CLIENT_H__

#include "sds.h"
#include <cJSON.h>
#include <stdbool.h>

struct edc_https_sse_client;
struct uv_loop_s;

/* Events from the SSE client. Called on the CLIENT's own network thread -- the caller MUST
 * marshal to its own thread (the MCP transport bridge does this via uv_async). |data| is:
 *   EVENT_EVENT: an sds holding one complete SSE `data:` payload (borrowed for the call);
 *   EVENT_ERROR / EVENT_DISCONNECTED: an sds with a human-readable reason (borrowed). */
#define EDC_SSE_EVENT_CONNECTED 0  /* HTTP 200 + event-stream established; data = NULL */
#define EDC_SSE_EVENT_EVENT 1      /* one data: event; data = sds (borrowed) */
#define EDC_SSE_EVENT_DISCONNECTED 2 /* connection lost; data = reason sds (borrowed) */
typedef void (*edc_sse_event_fn)(void *ctx, int ev, sds data);

/* Start an HTTPS GET to |url| on an independent network thread, expecting a long-lived
 * text/event-stream response. The thread parses SSE events (blank-line separated `data:` lines)
 * and invokes |fn| for each. On disconnect it backs off (1s..60s) and reconnects automatically
 * until stopped. The session id, when set, is sent as the Mcp-Session-Id header on each connect.
 *
 * |cacert| may be NULL (TLS verification disabled, matching edc_https_client's behaviour when
 * no CA is configured). |headers| is a cJSON object of extra request headers (borrowed; the
 * caller must keep it alive for the client's lifetime). */
extern struct edc_https_sse_client *edc_https_sse_client_new(const char *url, const char *cacert,
                                                             struct cJSON *headers, edc_sse_event_fn fn, void *ctx);
extern void edc_https_sse_client_free(struct edc_https_sse_client *c);

/* Update the session id used on subsequent (re)connects. Thread-safe: copies the string. */
extern void edc_https_sse_client_set_session_id(struct edc_https_sse_client *c, const char *session_id);

/* Test seam optionally used by unit tests is not needed: tests drive a real local HTTPS stub. */

#endif /* __EDC_HTTPS_SSE_CLIENT_H__ */
