/* test_mcp_transport_bridge: the shared uv_async + mutex-queue marshalling layer. Exercises
 * multi-item drains, NULL/closing guards, and teardown with queued items still pending. */

#include "edc_mcp_transport.h"
#include "edc_mcp_transport_internal.h"
#include "uv.h"
#include "sds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(c, ...) do { if (c) g_pass++; else { fprintf(stderr, "FAIL: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); g_fail++; } } while (0)

struct seen
{
    int replies, notifies, disconnects;
    int64_t ids[16];
    char methods[16][64];
    char reasons[16][64];
};

static void on_reply(void *ctx, struct edc_mcp_reply *r)
{
    struct seen *s = ctx;
    if (s->replies < 16) s->ids[s->replies] = r->id;
    s->replies++;
}
static void on_notify(void *ctx, const char *method, cJSON *params)
{
    struct seen *s = ctx;
    (void)params;
    if (s->notifies < 16) snprintf(s->methods[s->notifies], 64, "%s", method ? method : "");
    s->notifies++;
}
static void on_disc(void *ctx, const char *reason)
{
    struct seen *s = ctx;
    if (s->disconnects < 16) snprintf(s->reasons[s->disconnects], 64, "%s", reason ? reason : "");
    s->disconnects++;
}
static void fake_send(struct edc_mcp_transport *t, const char *f) { (void)t; (void)f; }
static void fake_cancel(struct edc_mcp_transport *t, int64_t id) { (void)t; (void)id; }
static void fake_close(struct edc_mcp_transport *t) { (void)t; }

static struct edc_mcp_reply *mkreply(int64_t id)
{
    struct edc_mcp_reply *r = calloc(1, sizeof(*r));
    r->id = id;
    r->result = cJSON_Parse("{\"v\":true}");
    return r;
}

static void drain(uv_loop_t *loop)
{
    for (int i = 0; i < 20; i++) uv_run(loop, UV_RUN_NOWAIT);
}

int main(void)
{
    setbuf(stdout, NULL);
    printf("test_mcp_transport_bridge\n");
    uv_loop_t loop;
    uv_loop_init(&loop);
    struct seen s;
    memset(&s, 0, sizeof(s));

    struct edc_mcp_transport *t = edc_mcp_transport_base_new(&loop, on_reply, on_notify, &s);
    CHECK(t != NULL, "base transport created");
    if (!t) return 1;
    edc_mcp_transport_set_callbacks(t, on_reply, on_notify, on_disc, &s);
    edc_mcp_transport_set_impl(t, NULL, fake_send, fake_cancel, fake_close);

    /* NULL guards. */
    CHECK(edc_mcp_transport_enqueue_reply(t, NULL) == false, "NULL reply refused");
    CHECK(edc_mcp_transport_enqueue_reply(NULL, NULL) == false, "NULL transport reply refused");
    CHECK(edc_mcp_transport_enqueue_notify(t, NULL, NULL) == false, "NULL notify refused");
    CHECK(edc_mcp_transport_enqueue_notify(NULL, "x", NULL) == false, "NULL transport notify refused");
    CHECK(edc_mcp_transport_enqueue_disconnect(NULL, "x") == false, "NULL transport disconnect refused");
    CHECK(edc_mcp_transport_send(NULL, "{}") == false, "NULL transport send refused");
    CHECK(edc_mcp_transport_send(t, NULL) == false, "NULL frame refused");
    CHECK(edc_mcp_transport_loop(NULL) == NULL, "NULL transport loop NULL");
    edc_mcp_transport_cancel(NULL, 1);
    edc_mcp_transport_free(NULL);
    edc_mcp_reply_free(NULL); /* no-op */

    /* Enqueue several of each kind before the loop runs: multi-node drain loops. */
    for (int i = 0; i < 4; i++)
        CHECK(edc_mcp_transport_enqueue_reply(t, mkreply(100 + i)), "reply %d queued", i);
    CHECK(edc_mcp_transport_enqueue_notify(t, "notifications/a", cJSON_Parse("{\"x\":1}")), "notify a queued");
    CHECK(edc_mcp_transport_enqueue_notify(t, "notifications/b", NULL), "notify b queued");
    CHECK(edc_mcp_transport_enqueue_disconnect(t, "bye"), "disconnect queued");
    drain(&loop);
    CHECK(s.replies == 4, "four replies drained (got %d)", s.replies);
    CHECK(s.notifies == 2, "two notifications drained (got %d)", s.notifies);
    CHECK(s.disconnects == 1 && strcmp(s.reasons[0], "bye") == 0, "disconnect delivered");
    /* The queue is LIFO (head insertion); ordering WITHIN each queue is deterministic. */
    CHECK(strcmp(s.methods[0], "notifications/b") == 0 && strcmp(s.methods[1], "notifications/a") == 0,
          "notification order preserved (LIFO)");
    for (int i = 0; i < 4; i++) CHECK(s.ids[i] == 103 - i, "reply id %d preserved", i);

    /* send/cancel go through the subclass hooks. */
    CHECK(edc_mcp_transport_send(t, "{}"), "send dispatched");
    edc_mcp_transport_cancel(t, 1);
    CHECK(edc_mcp_transport_loop(t) == (struct uv_loop_s *)&loop, "loop accessor correct");

    /* Teardown with queued-but-undrained items: the base_free drain path. */
    edc_mcp_transport_enqueue_reply(t, mkreply(200));
    edc_mcp_transport_enqueue_notify(t, "notifications/z", NULL);
    edc_mcp_transport_free(t);
    drain(&loop); /* the async close callback frees the transport */

    printf("%d passed, %d failed\n", g_pass, g_fail);
    uv_loop_close(&loop);
    return g_fail ? 1 : 0;
}
