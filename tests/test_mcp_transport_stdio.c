/* test_mcp_transport_stdio: spawn a NDJSON MCP server, exchange JSON-RPC over stdin/stdout,
 * and assert replies reach reply_fn on the runner loop thread. The fake server writes its reply
 * in two chunks (no newline until the end), exercising partial-line accumulation. */

#include "edc_mcp_transport.h"
#include "edc_mcp_jsonrpc.h"
#include "sds.h"
#include "uv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { fprintf(stderr, "    FAIL: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); g_fail++; } \
    else { printf("    ok: "); printf(__VA_ARGS__); printf("\n"); g_pass++; } \
} while (0)

static const char *kServerScript =
    "import sys,time,json\n"
    "for line in sys.stdin:\n"
    "    line=line.strip()\n"
    "    if not line: continue\n"
    "    req=json.loads(line)\n"
    "    i=req.get('id',0)\n"
    "    m=req.get('method','')\n"
    "    if m=='malformed':\n"
    "        sys.stdout.write('not json\\n'); sys.stdout.flush(); continue\n"
    "    if m=='hang':\n"
    "        time.sleep(5); continue\n"
    "    if m=='quit':\n"
    "        sys.exit(0)\n"
    "    if m=='rpcmethod':\n"
    "        out=json.dumps({'jsonrpc':'2.0','id':i,'error':{'code':-32601,'message':'nope'}})\n"
    "    elif m=='srvnotify':\n"
    "        out=json.dumps({'jsonrpc':'2.0','method':'notifications/tools/list_changed','params':{}})\n"
    "    else:\n"
    "        out=json.dumps({'jsonrpc':'2.0','id':i,'result':{'ok':True}})\n"
    "    half=len(out)//2\n"
    "    sys.stdout.write(out[:half]); sys.stdout.flush()\n"
    "    time.sleep(0.05)\n"
    "    sys.stdout.write(out[half:]+'\\n'); sys.stdout.flush()\n";

struct ctx
{
    int replies;
    uv_thread_t runner_tid;
    int reply_on_runner;
    int result_ok;
    int got_error;
    char last_method[128];
    int notifies;
    int64_t got_ids[8];   /* ids of replies, to verify none were lost */
    uv_loop_t *loop;
    volatile int runner_stop;
};

static void on_reply(void *p, struct edc_mcp_reply *reply)
{
    struct ctx *c = p;
    int slot = c->replies < 8 ? c->replies : 7;
    c->got_ids[slot] = reply->id;
    c->replies++;
    uv_thread_t self = uv_thread_self();
    c->reply_on_runner = uv_thread_equal(&self, &c->runner_tid);
    c->result_ok = reply->result && cJSON_IsTrue(cJSON_GetObjectItem(reply->result, "ok"));
    if (reply->error) c->got_error++;
}

static void on_notify(void *p, const char *method, cJSON *params)
{
    struct ctx *c = p;
    (void)params;
    c->notifies++;
    snprintf(c->last_method, sizeof(c->last_method), "%s", method ? method : "");
}

static void runner_thread(void *arg)
{
    struct ctx *c = (struct ctx *)arg;
    while (!c->runner_stop)
    {
        uv_run(c->loop, UV_RUN_NOWAIT);
        uv_sleep(2);
    }
}

int main(void)
{
    setbuf(stdout, NULL);
    printf("test_mcp_transport_stdio\n");

    /* Write the fake server script to a temp file. */
    const char *tmp = getenv("TEST_TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char script[512], cmd[700];
    snprintf(script, sizeof(script), "%s/ec-mcp-stdio-server-XXXXXX.py", tmp);
    FILE *sf = fopen(script, "w");
    if (!sf) { perror("fopen"); return 1; }
    fputs(kServerScript, sf);
    fclose(sf);

    uv_loop_t loop;
    uv_loop_init(&loop);
    struct ctx c;
    memset(&c, 0, sizeof(c));
    c.loop = &loop;
    uv_thread_create(&c.runner_tid, runner_thread, &c);

    /* A command that cannot be spawned returns NULL (uv_spawn failure path). */
    CHECK(edc_mcp_transport_stdio_new(&loop, "/nonexistent/mcp-binary", NULL, NULL, NULL, 1000,
                                      NULL, on_reply, on_notify, &c) == NULL,
          "missing command -> transport creation fails");

    cJSON *args = cJSON_CreateArray();
    cJSON_AddItemToArray(args, cJSON_CreateString(script));
    struct edc_mcp_transport *t =
        edc_mcp_transport_stdio_new(&loop, "python3", args, NULL, NULL, 5000, NULL, on_reply, on_notify, &c);
    cJSON_Delete(args);
    CHECK(t != NULL, "stdio transport created");
    if (t)
    {
        sds frame = edc_mcp_jsonrpc_request(7, "tools/call", NULL);
        CHECK(edc_mcp_transport_send(t, frame), "frame sent to stdin");
        sdsfree(frame);
        for (int i = 0; i < 200 && c.replies == 0; i++)
            uv_sleep(10);
        CHECK(c.replies == 1, "one reply delivered (got %d)", c.replies);
        CHECK(c.reply_on_runner, "reply_fn ran on the runner loop thread");
        CHECK(c.result_ok, "reply carried the parsed result across the split write");
        edc_mcp_transport_free(t);
    }

    /* Concurrent writes: queue three requests before any reply arrives. The old single-buffer
     * writer dropped frames here; the FIFO queue must deliver all three with their own ids. */
    printf("\n-- concurrent writes (3 in-flight tools/call)\n");
    {
        c.replies = 0;
        c.result_ok = 1;
        cJSON *args = cJSON_CreateArray();
        cJSON_AddItemToArray(args, cJSON_CreateString(script));
        struct edc_mcp_transport *t2 =
            edc_mcp_transport_stdio_new(&loop, "python3", args, NULL, NULL, 5000, NULL, on_reply, on_notify, &c);
        cJSON_Delete(args);
        CHECK(t2 != NULL, "second transport created");
        if (t2)
        {
            for (int64_t id = 11; id <= 13; id++)
            {
                sds frame = edc_mcp_jsonrpc_request(id, "tools/call", NULL);
                edc_mcp_transport_send(t2, frame);
                sdsfree(frame);
            }
            for (int i = 0; i < 800 && c.replies < 3; i++)
                uv_sleep(10);
            CHECK(c.replies == 3, "all three replies delivered (got %d)", c.replies);
            int ids = 0;
            for (int i = 0; i < c.replies && i < 8; i++)
                if (c.got_ids[i] >= 11 && c.got_ids[i] <= 13) ids++;
            CHECK(ids == 3, "all three ids accounted for (got %d)", ids);
            edc_mcp_transport_free(t2);
        }
    }

    /* Error reply, server notification, and malformed line: exercise handle_line branches. */
    printf("\n-- error reply / notification / malformed\n");
    {
        c.replies = 0; c.got_error = 0; c.notifies = 0; c.result_ok = 1;
        cJSON *args = cJSON_CreateArray();
        cJSON_AddItemToArray(args, cJSON_CreateString(script));
        struct edc_mcp_transport *t3 =
            edc_mcp_transport_stdio_new(&loop, "python3", args, NULL, NULL, 5000, NULL, on_reply, on_notify, &c);
        cJSON_Delete(args);
        CHECK(t3 != NULL, "third transport created");
        if (t3)
        {
            sds f = edc_mcp_jsonrpc_request(21, "rpcmethod", NULL);
            edc_mcp_transport_send(t3, f); sdsfree(f);
            for (int i = 0; i < 100 && c.replies == 0; i++) { uv_run(&loop, UV_RUN_NOWAIT); uv_sleep(10); }
            CHECK(c.replies == 1 && c.got_error == 1, "JSON-RPC error surfaced as error reply");

            f = edc_mcp_jsonrpc_request(22, "srvnotify", NULL);
            edc_mcp_transport_send(t3, f); sdsfree(f);
            for (int i = 0; i < 100 && c.notifies == 0; i++) { uv_run(&loop, UV_RUN_NOWAIT); uv_sleep(10); }
            CHECK(c.notifies >= 1 && strcmp(c.last_method, "notifications/tools/list_changed") == 0,
                  "server notification delivered: '%s'", c.last_method);

            f = edc_mcp_jsonrpc_request(23, "malformed", NULL);
            edc_mcp_transport_send(t3, f); sdsfree(f);
            uv_sleep(100); /* malformed line is logged, no reply/notify */
            edc_mcp_transport_free(t3);
        }
    }

    /* Request timeout: a server that never replies produces an error reply from the
     * per-inflight timer, not a hung call. */
    printf("\n-- request timeout\n");
    {
        c.replies = 0; c.got_error = 0;
        cJSON *args = cJSON_CreateArray();
        cJSON_AddItemToArray(args, cJSON_CreateString(script));
        struct edc_mcp_transport *t4 = edc_mcp_transport_stdio_new(&loop, "python3", args, NULL, NULL, 200,
                                                                   NULL, on_reply, on_notify, &c);
        cJSON_Delete(args);
        CHECK(t4 != NULL, "short-timeout transport created");
        if (t4)
        {
            sds f = edc_mcp_jsonrpc_request(31, "hang", NULL);
            edc_mcp_transport_send(t4, f); sdsfree(f);
            for (int i = 0; i < 150 && c.replies == 0; i++) { uv_run(&loop, UV_RUN_NOWAIT); uv_sleep(10); }
            CHECK(c.replies == 1 && c.got_error == 1, "timeout produced an error reply");
            edc_mcp_transport_free(t4);
        }
    }

    /* Server exit while a call is in flight: EOF fails the pending call. */
    printf("\n-- server exit (EOF)\n");
    {
        c.replies = 0; c.got_error = 0;
        cJSON *args = cJSON_CreateArray();
        cJSON_AddItemToArray(args, cJSON_CreateString(script));
        struct edc_mcp_transport *t5 = edc_mcp_transport_stdio_new(&loop, "python3", args, NULL, NULL, 5000,
                                                                   NULL, on_reply, on_notify, &c);
        cJSON_Delete(args);
        CHECK(t5 != NULL, "transport created for EOF test");
        if (t5)
        {
            sds f = edc_mcp_jsonrpc_request(32, "quit", NULL);
            edc_mcp_transport_send(t5, f); sdsfree(f);
            for (int i = 0; i < 150 && c.replies == 0; i++) { uv_run(&loop, UV_RUN_NOWAIT); uv_sleep(10); }
            CHECK(c.replies == 1 && c.got_error == 1, "server exit surfaced as error reply");
            edc_mcp_transport_free(t5);
        }
    }

    /* Cancelling a middle inflight among several: exercises the remove-from-middle branch
     * of inflight_finish and the EOF failure of the remaining calls. */
    printf("\n-- cancel middle inflight\n");
    {
        c.replies = 0; c.got_error = 0;
        cJSON *args = cJSON_CreateArray();
        cJSON_AddItemToArray(args, cJSON_CreateString(script));
        struct edc_mcp_transport *t6 = edc_mcp_transport_stdio_new(&loop, "python3", args, NULL, NULL, 5000,
                                                                   NULL, on_reply, on_notify, &c);
        cJSON_Delete(args);
        CHECK(t6 != NULL, "transport created for middle-cancel test");
        if (t6)
        {
            for (int64_t id = 41; id <= 43; id++)
            {
                sds f = edc_mcp_jsonrpc_request(id, "hang", NULL);
                edc_mcp_transport_send(t6, f); sdsfree(f);
            }
            uv_sleep(50); /* let the server see all three */
            edc_mcp_transport_cancel(t6, 42);
            for (int i = 0; i < 200 && c.replies < 3; i++) { uv_run(&loop, UV_RUN_NOWAIT); uv_sleep(10); }
            CHECK(c.replies >= 1 && c.got_error >= 1, "middle cancel produced error replies");
            edc_mcp_transport_free(t6);
        }
    }

    /* Let every deferred cleanup timer finish before stopping the loop. */
    for (int i = 0; i < 100; i++) { uv_run(&loop, UV_RUN_NOWAIT); uv_sleep(5); }
    c.runner_stop = 1;
    uv_thread_join(&c.runner_tid);
    for (int i = 0; i < 50; i++) uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);

    snprintf(cmd, sizeof(cmd), "rm -f '%s'", script);
    system(cmd);
    printf("\n=== %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
