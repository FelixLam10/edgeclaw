/* test_mcp_transport_spawn_fail: one isolated scenario -- stdio transport creation fails when
 * the command does not exist. Kept in its own binary so the deferred cleanup timers of a failed
 * spawn cannot interleave with the many create/free cycles in test_mcp_transport_stdio. */

#include "edc_mcp_transport.h"
#include "uv.h"
#include "sds.h"

#include <stdio.h>

static void no_reply(void *ctx, struct edc_mcp_reply *r) { (void)ctx; (void)r; }
static void no_notify(void *ctx, const char *m, cJSON *p) { (void)ctx; (void)m; (void)p; }

int main(void)
{
    setbuf(stdout, NULL);
    printf("test_mcp_transport_spawn_fail\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    int ctx = 0;
    struct edc_mcp_transport *t = edc_mcp_transport_stdio_new(
        &loop, "/nonexistent/mcp-binary", NULL, NULL, NULL, 1000, NULL, no_reply, no_notify, &ctx);
    if (t != NULL)
    {
        fprintf(stderr, "FAIL: missing command unexpectedly created a transport\n");
        return 1;
    }
    /* Let libuv finish the close callbacks queued by the failed spawn. */
    for (int i = 0; i < 100; i++) { uv_run(&loop, UV_RUN_NOWAIT); uv_sleep(5); }
    printf("OK: missing command refused, no crash\n");
    uv_loop_close(&loop);
    return 0;
}
