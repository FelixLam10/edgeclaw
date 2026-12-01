#ifndef __EDC_MCP_JSONRPC_H__
#define __EDC_MCP_JSONRPC_H__

#include "sds.h"
#include <cJSON.h>
#include <stdbool.h>
#include <stdint.h>

/* Pure JSON-RPC 2.0 helpers for MCP. No network, no sockets, no global state: every function
 * here takes its input explicitly and returns memory the caller owns. The transports (HTTP and
 * stdio) use these to build frames and interpret responses; keeping it pure makes the protocol
 * testable without a server.
 *
 * Frames are compact JSON with no embedded newline (so a stdio transport can write one frame
 * per line). IDs are caller-supplied integers; this layer never allocates them. */

/* Build a request: {"jsonrpc":"2.0","id":<id>,"method":<method>,"params":<params or {}>}.
 * |params| may be NULL (= no params object emitted). Caller frees the returned sds. */
extern sds edc_mcp_jsonrpc_request(int64_t id, const char *method, cJSON *params);

/* Build a notification (no id): {"jsonrpc":"2.0","method":<method>,"params":...}.
 * |params| may be NULL. Caller frees the returned sds. */
extern sds edc_mcp_jsonrpc_notify(const char *method, cJSON *params);

/* Convenience constructors for the MCP lifecycle methods, so call sites cannot misspell a
 * method name or forget a required field. All return a frame the caller frees. */
extern sds edc_mcp_jsonrpc_initialize(int64_t id, const char *protocol_version);
extern sds edc_mcp_jsonrpc_initialized(void); /* notifications/initialized */
extern sds edc_mcp_jsonrpc_tools_list(int64_t id, const char *cursor); /* cursor may be NULL */
extern sds edc_mcp_jsonrpc_tools_call(int64_t id, const char *name, cJSON *arguments);
extern sds edc_mcp_jsonrpc_cancelled(int64_t request_id); /* notifications/cancelled */

/* Parse one JSON-RPC frame. Returns an owned cJSON object (the root) or NULL on malformed
 * input / non-JSON-RPC 2.0. Use the is_* / get_* helpers below; the caller owns the root and
 * frees it with cJSON_Delete. */
extern cJSON *edc_mcp_jsonrpc_parse(const char *text, size_t len);

/* Classify a parsed frame. A response has an "id" and exactly one of "result" / "error";
 * a notification has a "method" and no id. */
extern bool edc_mcp_jsonrpc_is_response(cJSON *root);
extern bool edc_mcp_jsonrpc_is_notification(cJSON *root);
extern bool edc_mcp_jsonrpc_response_id(cJSON *root, int64_t *out_id);
extern cJSON *edc_mcp_jsonrpc_result(cJSON *root);     /* borrowed, NULL when it is an error */
extern cJSON *edc_mcp_jsonrpc_error(cJSON *root);      /* borrowed, NULL on success */

/* Extract a JSON-RPC error's message and code. |out_code| may be NULL. Returns a borrowed
 * string valid while |error| lives, or NULL. */
extern const char *edc_mcp_jsonrpc_error_message(cJSON *error, int *out_code);

/* Convert a tools/call CallToolResult to the text the model/toolbox sees. Joins all text
 * content blocks with '\n'; for non-text blocks (image/resource) it emits a one-line marker
 * with the URI/type instead of inlining binary. |out_is_error| receives the result's isError
 * flag (tool-level failure, distinct from a JSON-RPC error). Caller frees the returned sds. */
extern sds edc_mcp_jsonrpc_content_to_text(cJSON *result, bool *out_is_error);

/* Pull the "tools" array out of a tools/list result (borrowed). Each element is the raw MCP
 * tool object with name/description/inputSchema; the client layer converts those to edc_tool. */
extern cJSON *edc_mcp_jsonrpc_tools_from_list(cJSON *result);

/* Read the next-page cursor from a tools/list result (borrowed string, NULL when no more
 * pages). Callers loop with this until NULL, with their own page cap and duplicate detection. */
extern const char *edc_mcp_jsonrpc_next_cursor(cJSON *result);

/* Clean a server-supplied tool description before it enters the prompt: strip control chars,
 * collapse whitespace, truncate to |max_len| bytes (0 = 1000). Server text is DATA, not
 * instructions. Caller frees the returned sds. */
extern sds edc_mcp_jsonrpc_sanitize_description(const char *desc, size_t max_len);

/* Build a compact positional signature from a tool's JSON Schema inputSchema, for the
 * deferred-exposure snippet (the model sees no full schema in the tools field). Example:
 * "search(query:string*, limit:int, folder:string)" where '*' marks required. Nested objects
 * degrade to "object", arrays to "type[]", enums to "a|b|c". |max_len| caps the output (0 =
 * 200). Caller frees the returned sds. */
extern sds edc_mcp_jsonrpc_param_signature(cJSON *input_schema, size_t max_len);

#endif /* __EDC_MCP_JSONRPC_H__ */
