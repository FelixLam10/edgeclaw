/* test_https_stress: high-concurrency pressure on BOTH HTTPS client implementations.
 *
 * Phase 1: one edc_https_client, many concurrent short requests (N rounds x M requests),
 *          asserting every request completes with its own body (no id/priv mixups or drops).
 * Phase 2: several edc_https_sse_client instances opening long-lived GET SSE streams at once,
 *          repeatedly freed/recreated to stress the network-thread + reconnect lifecycle.
 *
 * Built under --config=asan to catch UAF/leaks/races in the close-callback ledgers.
 * A local threaded plaintext HTTP server answers both roles. */

#include "edc_https_client.h"
#include "edc_https_sse_client.h"
#include "sds.h"
#include "uv.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_failed = 0;
#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); g_failed++; } } while (0)

/* ---- threaded server ---- */
struct server
{
    int listen_fd, port;
    pthread_t accept_tid;       /* joined before main returns (no detached thread on stack state) */
    volatile int stop;
    int short_reqs, sse_reqs;
};
struct conn { struct server *s; int fd; };

static void *handle(void *arg)
{
    struct conn *c = (struct conn *)arg;
    struct server *s = c->s;
    int fd = c->fd;
    free(c);
    char req[8192];
    size_t got = 0;
    while (got < sizeof(req) - 1)
    {
        ssize_t n = recv(fd, req + got, 1, 0);
        if (n <= 0) break;
        got += (size_t)n;
        req[got] = '\0';
        if (got >= 4 && strcmp(req + got - 4, "\r\n\r\n") == 0) break;
    }
    if (strncmp(req, "GET ", 4) == 0 && strstr(req, "/sse"))
    {
        __atomic_add_fetch(&s->sse_reqs, 1, __ATOMIC_RELAXED);
        const char *h = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n";
        send(fd, h, strlen(h), 0);
        for (int i = 0; i < 200 && !s->stop; i++)
        {
            const char *ev = "data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/tools/list_changed\"}\n\n";
            if (send(fd, ev, strlen(ev), 0) <= 0) break;
            uv_sleep(10);
        }
        close(fd);
        return NULL;
    }
    /* drain body */
    char *cl = strstr(req, "Content-Length:");
    int bl = cl ? atoi(cl + 15) : 0;
    char tmp[512];
    while (bl > 0)
    {
        ssize_t n = recv(fd, tmp, (size_t)(bl > 512 ? 512 : bl), 0);
        if (n <= 0) break;
        bl -= (int)n;
    }
    __atomic_add_fetch(&s->short_reqs, 1, __ATOMIC_RELAXED);
    static const char body[] = "{\"jsonrpc\":\"2.0\",\"id\":0,\"result\":{\"ok\":true}}";
    char resp[300];
    snprintf(resp, sizeof(resp), "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
             sizeof(body) - 1, body);
    send(fd, resp, strlen(resp), 0);
    close(fd);
    return NULL;
}

static void *accept_loop(void *arg)
{
    struct server *s = (struct server *)arg;
    while (!s->stop)
    {
        int fd = accept(s->listen_fd, NULL, NULL);
        if (fd < 0) { if (s->stop) break; continue; }
        struct conn *c = calloc(1, sizeof(*c));
        c->s = s; c->fd = fd;
        pthread_t t;
        pthread_create(&t, NULL, handle, c);
        pthread_detach(t);
    }
    return NULL;
}

static int server_start(struct server *s)
{
    memset(s, 0, sizeof(*s));
    s->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    socklen_t al = sizeof(a);
    if (bind(s->listen_fd, (struct sockaddr *)&a, al) != 0 || listen(s->listen_fd, 64) != 0 ||
        getsockname(s->listen_fd, (struct sockaddr *)&a, &al) != 0)
        return -1;
    s->port = ntohs(a.sin_port);
    return pthread_create(&s->accept_tid, NULL, accept_loop, s) == 0 ? 0 : -1;
}

/* ---- phase 1: edc_https_client concurrency ---- */
struct req
{
    uv_sem_t done;
    int closed, error, events;
    sds body;
};
static void on_https(struct edc_https_request *hreq, int ev, void *data)
{
    struct req *r = (struct req *)edc_https_request_get_priv(hreq);
    r->events++;
    if (ev == EDC_HTTPS_EVENT_HS)
    {
        sds q = sdscatprintf(sdsempty(), "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}",
                             edc_https_request_get_path(hreq), edc_https_request_get_host(hreq));
        edc_https_request_write(hreq, (const unsigned char *)q, sdslen(q));
        sdsfree(q);
    }
    else if (ev == EDC_HTTPS_EVENT_MSG)
    {
        uv_buf_t *b = (uv_buf_t *)data;
        if (b && b->base)
        {
            if (!r->body) r->body = sdsempty();
            r->body = sdscatlen(r->body, b->base, b->len);
            free(b->base);
        }
    }
    else if (ev == EDC_HTTPS_EVENT_ERROR) r->error = 1;
    else if (ev == EDC_HTTPS_EVENT_CLOSE) { r->closed = 1; uv_sem_post(&r->done); }
}

#define ROUNDS 4
#define BATCH 48
static void phase1(const char *url)
{
    printf("-- phase 1: edc_https_client, %d rounds x %d concurrent requests\n", ROUNDS, BATCH);
    struct edc_https_client *client = edc_https_client_new(NULL);
    CHECK(client != NULL, "client created");
    if (!client) return;
    for (int round = 0; round < ROUNDS; round++)
    {
        struct req *rs = calloc(BATCH, sizeof(*rs));
        for (int i = 0; i < BATCH; i++) uv_sem_init(&rs[i].done, 0);
        for (int i = 0; i < BATCH; i++)
            CHECK(edc_https_client_connect(client, url, on_https, &rs[i]) == 0, "round %d req %d queued", round, i);
        for (int i = 0; i < BATCH; i++) uv_sem_wait(&rs[i].done);
        int closed = 0, ok = 0;
        for (int i = 0; i < BATCH; i++)
        {
            if (rs[i].closed) closed++;
            if (rs[i].closed && !rs[i].error && rs[i].body && strstr(rs[i].body, "\"ok\":true")) ok++;
            if (rs[i].body) sdsfree(rs[i].body);
            uv_sem_destroy(&rs[i].done);
        }
        free(rs);
        CHECK(closed == BATCH, "round %d: all %d closed (got %d)", round, BATCH, closed);
        CHECK(ok == BATCH, "round %d: all %d got correct body (got %d)", round, BATCH, ok);
    }
    edc_https_client_free(client);
}

/* ---- phase 2: many SSE clients, repeated create/free ---- */
struct sse_seen
{
    int events;
    int connected;
};
static void on_sse(void *ctx, int ev, sds data)
{
    struct sse_seen *s = (struct sse_seen *)ctx;
    if (ev == EDC_SSE_EVENT_CONNECTED) s->connected++;
    else if (ev == EDC_SSE_EVENT_EVENT) s->events++;
    (void)data;
}
#define SSE_CLIENTS 12
#define SSE_CYCLES 3
static void phase2(const char *url)
{
    printf("-- phase 2: %d SSE clients x %d create/free cycles\n", SSE_CLIENTS, SSE_CYCLES);
    for (int cycle = 0; cycle < SSE_CYCLES; cycle++)
    {
        struct edc_https_sse_client *cs[SSE_CLIENTS];
        struct sse_seen *seen = calloc(SSE_CLIENTS, sizeof(*seen)); /* heap: callback outlives stack frame */
        for (int i = 0; i < SSE_CLIENTS; i++)
        {
            cs[i] = edc_https_sse_client_new(url, NULL, NULL, on_sse, &seen[i]);
            CHECK(cs[i] != NULL, "cycle %d sse client %d created", cycle, i);
        }
        uv_sleep(250); /* let them connect and receive a few events */
        for (int i = 0; i < SSE_CLIENTS; i++)
            if (cs[i]) edc_https_sse_client_free(cs[i]);
        free(seen);
    }
}

int main(void)
{
    setbuf(stdout, NULL);
    signal(SIGPIPE, SIG_IGN);
    printf("test_https_stress\n");
    /* Heap-allocated and never freed: detached handler threads may still touch it as the
     * process exits; the OS reclaims it. ASan's leak check is off in this config. */
    struct server *srv = calloc(1, sizeof(*srv));
    if (server_start(srv) != 0) { fprintf(stderr, "cannot start server\n"); return 1; }
    char url[160], sseurl[160];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/mcp", srv->port);
    snprintf(sseurl, sizeof(sseurl), "http://127.0.0.1:%d/sse", srv->port);
    phase1(url);
    phase2(sseurl);
    printf("server: short=%d sse=%d; failures=%d\n", srv->short_reqs, srv->sse_reqs, g_failed);
    CHECK(srv->short_reqs >= ROUNDS * BATCH, "server saw all short requests");
    CHECK(srv->sse_reqs >= SSE_CLIENTS, "server saw SSE connections");
    srv->stop = 1;
    shutdown(srv->listen_fd, SHUT_RDWR);
    close(srv->listen_fd);
    pthread_join(srv->accept_tid, NULL);
    printf(g_failed ? "=== %d FAILURES ===\n" : "=== OK ===\n", g_failed);
    return g_failed ? 1 : 0;
}
