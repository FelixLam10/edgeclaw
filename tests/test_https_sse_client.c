/* test_https_sse_client: the dedicated long-lived SSE GET client. A local plaintext HTTP server
 * keeps the connection open and pushes two data: events; the test asserts they are parsed and
 * delivered, and that the session id is sent on the request. */

#include "edc_https_sse_client.h"
#include "sds.h"
#include "uv.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { fprintf(stderr, "    FAIL: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); g_fail++; } \
    else { printf("    ok: "); printf(__VA_ARGS__); printf("\n"); g_pass++; } \
} while (0)

struct server
{
    int listen_fd, port;
    pthread_t thread;
    volatile int stop;
    char last_request[4096];
};

static void *server_thread(void *arg)
{
    struct server *s = (struct server *)arg;
    int fd = accept(s->listen_fd, NULL, NULL);
    if (fd < 0) return NULL;
    char req[4096];
    size_t got = 0;
    while (got < sizeof(req) - 1)
    {
        ssize_t n = recv(fd, req + got, 1, 0);
        if (n <= 0) break;
        got += (size_t)n;
        req[got] = '\0';
        if (got >= 4 && strcmp(req + got - 4, "\r\n\r\n") == 0) break;
    }
    memcpy(s->last_request, req, got + 1);
    if (strncmp(req, "GET /bad ", 9) == 0 || strncmp(req, "GET /bad HTTP", 13) == 0)
    {
        const char *h = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\n\r\n{}";
        send(fd, h, strlen(h), 0); close(fd); return NULL;
    }
    if (strncmp(req, "GET /404 ", 9) == 0 || strncmp(req, "GET /404 HTTP", 13) == 0)
    {
        const char *h = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n";
        send(fd, h, strlen(h), 0); close(fd); return NULL;
    }
    const char *headers = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n";
    send(fd, headers, strlen(headers), 0);
    /* Two events, then hold the connection open. */
    const char *events =
        "data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/tools/list_changed\"}\n\n"
        "data: hello\n\n";
    send(fd, events, strlen(events), 0);
    while (!s->stop) uv_sleep(10);
    close(fd);
    return NULL;
}

static int server_start(struct server *s)
{
    memset(s, 0, sizeof(*s));
    s->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s->listen_fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    socklen_t alen = sizeof(addr);
    if (bind(s->listen_fd, (struct sockaddr *)&addr, alen) != 0 || listen(s->listen_fd, 4) != 0 ||
        getsockname(s->listen_fd, (struct sockaddr *)&addr, &alen) != 0)
        return -1;
    s->port = ntohs(addr.sin_port);
    return pthread_create(&s->thread, NULL, server_thread, s) == 0 ? 0 : -1;
}

struct seen
{
    int connected;
    int events;
    sds payloads[4];
    int disconnects;
};

static void on_sse(void *ctx, int ev, sds data)
{
    struct seen *s = (struct seen *)ctx;
    if (ev == EDC_SSE_EVENT_CONNECTED) s->connected++;
    else if (ev == EDC_SSE_EVENT_EVENT)
    {
        if (s->events < 4) s->payloads[s->events] = sdsdup(data);
        s->events++;
    }
    else if (ev == EDC_SSE_EVENT_DISCONNECTED) s->disconnects++;
}

int main(void)
{
    setbuf(stdout, NULL);
    printf("test_https_sse_client\n");
    struct server srv;
    if (server_start(&srv) != 0) { fprintf(stderr, "cannot start server\n"); return 1; }

    char url[160];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/mcp", srv.port);
    struct seen s;
    memset(&s, 0, sizeof(s));
    struct edc_https_sse_client *c = edc_https_sse_client_new(url, NULL, NULL, on_sse, &s);
    CHECK(c != NULL, "sse client created");
    if (c)
    {
        edc_https_sse_client_set_session_id(c, "sess-99");
        for (int i = 0; i < 200 && (s.connected == 0 || s.events < 2); i++)
            uv_sleep(10);
        CHECK(s.connected >= 1, "CONNECTED delivered");
        CHECK(s.events >= 2, "two data events delivered (got %d)", s.events);
        if (s.events >= 2)
        {
            CHECK(strstr(s.payloads[0], "list_changed") != NULL, "first event is list_changed: '%s'", s.payloads[0]);
            CHECK(strcmp(s.payloads[1], "hello") == 0, "second event payload: '%s'", s.payloads[1]);
        }
        CHECK(strstr(srv.last_request, "Mcp-Session-Id: sess-99") != NULL, "session id sent on GET");
        CHECK(strstr(srv.last_request, "Accept: text/event-stream") != NULL, "SSE accept header sent");
        edc_https_sse_client_free(c);
    }

    /* Non-event-stream and non-2xx responses must never deliver CONNECTED/EVENT; the client
     * treats them as a failed stream and disconnects. */
    struct { const char *path; const char *label; } bad[] = {
        {"/bad", "non-SSE response"}, {"/404", "non-2xx response"}};
    for (int i = 0; i < 2; i++)
    {
        char badurl[180];
        snprintf(badurl, sizeof(badurl), "http://127.0.0.1:%d%s", srv.port, bad[i].path);
        struct seen bs;
        memset(&bs, 0, sizeof(bs));
        struct edc_https_sse_client *bc = edc_https_sse_client_new(badurl, NULL, NULL, on_sse, &bs);
        CHECK(bc != NULL, "client for %s created", bad[i].label);
        if (bc)
        {
            uv_sleep(300);
            CHECK(bs.connected == 0 && bs.events == 0, "%s: no CONNECTED/EVENT", bad[i].label);
            edc_https_sse_client_free(bc);
        }
    }

    srv.stop = 1;
    shutdown(srv.listen_fd, SHUT_RDWR);
    pthread_join(srv.thread, NULL);
    close(srv.listen_fd);
    for (int i = 0; i < 4; i++) if (s.payloads[i]) sdsfree(s.payloads[i]);
    printf("\n=== %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
