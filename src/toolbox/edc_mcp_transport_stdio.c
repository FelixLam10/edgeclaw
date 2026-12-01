#include "edc_mcp_transport_internal.h"
#include "edc_mcp_jsonrpc.h"
#include "edc_compat.h"
#include "edc_config.h"
#include "edc_platform.h"
#include "edc_sandbox_helper.h"
#include "edc_shell_env.h"
#include "log.h"
#include "sds.h"
#include "uv.h"
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <signal.h>
#include <unistd.h>
#endif

/* stdio transport: spawn the MCP server as a child, exchange newline-delimited JSON-RPC over
 * its stdin/stdout. Runs on the runner loop (uv_spawn + pipes use that loop); replies still go
 * through the shared bridge so the upper layer sees one uniform callback contract. The child is
 * spawned detached (own process group) and killed as a group on close, so an npx wrapper cannot
 * leave an orphaned grandchild. Its environment is the shell whitelist plus configured env only. */

struct stdio_impl
{
    uv_process_t proc;
    uv_pipe_t stdin_pipe;
    uv_pipe_t stdout_pipe;
    uv_pipe_t stderr_pipe;
    uv_timer_t timeout;     /* one timer, re-armed per request */
    int64_t pending_id;     /* id we are waiting for (0 = none) */
    sds out_buf;            /* partial stdout line */
    sds write_buf;          /* pending stdin write (serialised) */
    uv_write_t write_req;
    bool writing;
    bool write_pending;     /* a frame was queued while a write was in flight */
    bool exited;
    bool closing;
    int pending_closes;     /* handles still owing a close callback before im can be freed */
    struct edc_mcp_transport *transport;
    int timeout_ms;
};

/* Close-callback ledger: each handle we close owes one callback; the last one frees im. */
static void stdio_handle_closed(uv_handle_t *handle)
{
    struct stdio_impl *im = (struct stdio_impl *)handle->data;
    if (--im->pending_closes == 0)
    {
        if (im->out_buf) sdsfree(im->out_buf);
        if (im->write_buf) sdsfree(im->write_buf);
        free(im);
    }
}

static void close_handle(uv_handle_t *h)
{
    if (h && !uv_is_closing(h))
        uv_close(h, stdio_handle_closed);
}

static void kill_process_group(struct stdio_impl *im)
{
    if (im->exited)
        return;
#ifdef _WIN32
    uv_process_kill(&im->proc, 9);
#else
    if (im->proc.pid > 0)
        kill((pid_t)-im->proc.pid, SIGKILL); /* detached => pid is the group id */
#endif
}

static void on_timeout(uv_timer_t *timer)
{
    struct stdio_impl *im = (struct stdio_impl *)timer->data;
    if (!im || im->pending_id == 0)
        return;
    struct edc_mcp_reply *reply = calloc(1, sizeof(*reply));
    if (reply)
    {
        reply->id = im->pending_id;
        reply->error = sdsnew("MCP stdio: request timed out");
        if (!edc_mcp_transport_enqueue_reply(im->transport, reply))
            edc_mcp_reply_free(reply);
    }
    im->pending_id = 0;
}

/* Parse one stdout line as a JSON-RPC frame and route it. */
static void handle_line(struct stdio_impl *im, sds line)
{
    line = sdstrim(line, " \t\r");
    if (sdslen(line) == 0)
        return;
    cJSON *root = edc_mcp_jsonrpc_parse(line, sdslen(line));
    if (!root)
    {
        log_warn("mcp stdio: malformed JSON-RPC line (%zu bytes)", sdslen(line));
        return;
    }
    if (edc_mcp_jsonrpc_is_response(root))
    {
        int64_t id = 0;
        edc_mcp_jsonrpc_response_id(root, &id);
        struct edc_mcp_reply *reply = calloc(1, sizeof(*reply));
        if (reply)
        {
            reply->id = id;
            cJSON *err = edc_mcp_jsonrpc_error(root);
            if (err)
            {
                int code = 0;
                const char *msg = edc_mcp_jsonrpc_error_message(err, &code);
                reply->error = sdscatprintf(sdsempty(), "MCP error %d: %s", code, msg ? msg : "unknown");
                reply->is_protocol_error = true;
            }
            else
            {
                cJSON *result = edc_mcp_jsonrpc_result(root);
                reply->result = result ? cJSON_Duplicate(result, 1) : NULL;
            }
            if (im->pending_id == id)
            {
                uv_timer_stop(&im->timeout);
                im->pending_id = 0;
            }
            if (!edc_mcp_transport_enqueue_reply(im->transport, reply))
                edc_mcp_reply_free(reply);
        }
    }
    else if (edc_mcp_jsonrpc_is_notification(root))
    {
        cJSON *method = cJSON_GetObjectItem(root, "method");
        cJSON *params = cJSON_GetObjectItem(root, "params");
        edc_mcp_transport_enqueue_notify(im->transport,
                                         cJSON_IsString(method) ? method->valuestring : "",
                                         cJSON_IsObject(params) ? params : NULL);
    }
    cJSON_Delete(root);
}

static void on_stdout(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf)
{
    struct stdio_impl *im = (struct stdio_impl *)stream->data;
    if (nread < 0)
    {
        if (buf && buf->base) free(buf->base);
        /* EOF / error: if a request was in flight, fail it. */
        if (im->pending_id && !im->closing)
        {
            struct edc_mcp_reply *reply = calloc(1, sizeof(*reply));
            if (reply)
            {
                reply->id = im->pending_id;
                reply->error = sdsnew("MCP stdio: server exited");
                if (!edc_mcp_transport_enqueue_reply(im->transport, reply))
                    edc_mcp_reply_free(reply);
            }
            im->pending_id = 0;
        }
        return;
    }
    if (buf && buf->base)
    {
        im->out_buf = sdscatlen(im->out_buf ? im->out_buf : sdsempty(), buf->base, (size_t)nread);
        free(buf->base);
        /* Split on newlines; keep the trailing partial line. */
        sds rest = im->out_buf;
        char *nl;
        while ((nl = strchr(rest, '\n')) != NULL)
        {
            sds line = sdsnewlen(rest, (size_t)(nl - rest));
            handle_line(im, line);
            sdsfree(line);
            size_t consumed = (size_t)(nl - rest) + 1;
            sdsrange(rest, (ssize_t)consumed, -1); /* in-place: drops the consumed prefix */
        }
        im->out_buf = rest;
    }
}

static void on_stderr(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf)
{
    (void)stream;
    if (nread > 0 && buf && buf->base)
    {
        /* Server stderr is diagnostics, not protocol. Log a bounded slice. */
        size_t n = (size_t)nread > 512 ? 512 : (size_t)nread;
        log_warn("mcp stdio stderr: %.*s", (int)n, buf->base);
    }
    if (buf && buf->base)
        free(buf->base);
}

static void alloc_buf(uv_handle_t *handle, size_t suggested, uv_buf_t *buf)
{
    (void)handle;
    buf->base = malloc(suggested);
    buf->len = suggested;
}

static void on_write(uv_write_t *req, int status)
{
    struct stdio_impl *im = (struct stdio_impl *)req->data;
    if (status < 0)
        log_warn("mcp stdio: write failed: %s", uv_strerror(status));
    im->writing = false;
    if (im->write_pending && !im->closing && !im->exited)
    {
        im->write_pending = false;
        im->writing = true;
        uv_buf_t wb = uv_buf_init(im->write_buf, (unsigned int)sdslen(im->write_buf));
        im->write_req.data = im;
        uv_write(&im->write_req, (uv_stream_t *)&im->stdin_pipe, &wb, 1, on_write);
    }
}

static void stdio_send(struct edc_mcp_transport *t, const char *frame)
{
    struct stdio_impl *im = (struct stdio_impl *)edc_mcp_transport_impl(t);
    if (!im || im->exited || im->closing)
        return;
    /* Newline-delimited JSON-RPC. Queue the write (only one in flight). */
    if (im->write_buf)
        sdsfree(im->write_buf);
    im->write_buf = sdscatprintf(sdsnew(frame), "\n");
    /* Track the pending id for timeout. */
    cJSON *root = cJSON_Parse(frame);
    cJSON *idnode = root ? cJSON_GetObjectItem(root, "id") : NULL;
    if (cJSON_IsNumber(idnode))
    {
        im->pending_id = (int64_t)idnode->valuedouble;
        uv_timer_start(&im->timeout, on_timeout, (uint64_t)im->timeout_ms, 0);
    }
    if (root) cJSON_Delete(root);
    if (im->writing)
    {
        im->write_pending = true; /* on_write will flush the newer write_buf */
        return;
    }
    im->writing = true;
    uv_buf_t wb = uv_buf_init(im->write_buf, (unsigned int)sdslen(im->write_buf));
    im->write_req.data = im;
    uv_write(&im->write_req, (uv_stream_t *)&im->stdin_pipe, &wb, 1, on_write);
}

static void stdio_cancel(struct edc_mcp_transport *t, int64_t id)
{
    struct stdio_impl *im = (struct stdio_impl *)edc_mcp_transport_impl(t);
    if (!im)
        return;
    if (im->pending_id == id)
    {
        uv_timer_stop(&im->timeout);
        im->pending_id = 0;
    }
    /* A running stdio call cannot be preempted mid-step; for simplicity cancel kills the whole
     * server, which is then respawned by the client state machine. */
    kill_process_group(im);
}

static void stdio_close(struct edc_mcp_transport *t)
{
    struct stdio_impl *im = (struct stdio_impl *)edc_mcp_transport_impl(t);
    if (!im)
        return;
    im->closing = true;
    uv_timer_stop(&im->timeout);
    kill_process_group(im);
    im->pending_closes = 5; /* proc + stdin + stdout + stderr + timeout */
    close_handle((uv_handle_t *)&im->proc);
    close_handle((uv_handle_t *)&im->stdin_pipe);
    close_handle((uv_handle_t *)&im->stdout_pipe);
    close_handle((uv_handle_t *)&im->stderr_pipe);
    close_handle((uv_handle_t *)&im->timeout);
}

static void on_proc_exit(uv_process_t *proc, int64_t exit_status, int term_signal)
{
    (void)exit_status; (void)term_signal;
    struct stdio_impl *im = (struct stdio_impl *)proc->data;
    if (im)
        im->exited = true;
}

struct edc_mcp_transport *edc_mcp_transport_stdio_new(struct uv_loop_s *loop, const char *command,
                                                      cJSON *args, cJSON *env, const char *cwd,
                                                      int timeout_ms, void *conf_ptr,
                                                      edc_mcp_reply_fn reply_fn, edc_mcp_notify_fn notify_fn,
                                                      void *ctx)
{
    struct edc_mcp_transport *t = edc_mcp_transport_base_new(loop, reply_fn, notify_fn, ctx);
    if (!t)
        return NULL;
    struct stdio_impl *im = calloc(1, sizeof(*im));
    if (!im)
    {
        edc_mcp_transport_base_free(t);
        return NULL;
    }
    im->transport = t;
    im->timeout_ms = timeout_ms > 0 ? timeout_ms : 15000;
    im->stdin_pipe.data = im;
    im->stdout_pipe.data = im;
    im->stderr_pipe.data = im;
    im->proc.data = im;
    im->timeout.data = im;
    uv_pipe_init((uv_loop_t *)loop, &im->stdin_pipe, 0);
    uv_pipe_init((uv_loop_t *)loop, &im->stdout_pipe, 0);
    uv_pipe_init((uv_loop_t *)loop, &im->stderr_pipe, 0);
    uv_timer_init((uv_loop_t *)loop, &im->timeout);

    /* argv: command followed by args. */
    char *argv[256];
    int argc = 0;
    argv[argc++] = (char *)command;
    if (args)
    {
        cJSON *a = NULL;
        cJSON_ArrayForEach(a, args)
        {
            if (cJSON_IsString(a) && argc < 255)
                argv[argc++] = a->valuestring;
        }
    }
    argv[argc] = NULL;

    /* stdin: parent writes (UV_READABLE_PIPE in this libuv's inverted semantics);
     * stdout/stderr: parent reads (UV_WRITABLE_PIPE). */
    uv_stdio_container_t stdio[3];
    stdio[0].flags = UV_CREATE_PIPE | UV_READABLE_PIPE;
    stdio[0].data.stream = (uv_stream_t *)&im->stdin_pipe;
    stdio[1].flags = UV_CREATE_PIPE | UV_WRITABLE_PIPE;
    stdio[1].data.stream = (uv_stream_t *)&im->stdout_pipe;
    stdio[2].flags = UV_CREATE_PIPE | UV_WRITABLE_PIPE;
    stdio[2].data.stream = (uv_stream_t *)&im->stderr_pipe;

    uv_process_options_t opts = {0};
    opts.exit_cb = on_proc_exit;
    opts.file = command;
    opts.args = argv;
    opts.cwd = cwd;
    opts.stdio = stdio;
    opts.stdio_count = 3;
    const struct edc_platform_caps *caps = edc_platform_caps();
    opts.flags |= (caps->spawn_mode == EDC_SPAWN_HIDE) ? UV_PROCESS_WINDOWS_HIDE : UV_PROCESS_DETACHED;

    /* Environment: shell whitelist + configured env (no full inheritance). Track which entries
     * are ours to free: whitelist strings are owned by edc_shell_env_free; configured entries we
     * build here and free after uv_spawn (which copies envp). */
    char **envp = edc_shell_env_build();
    int base = 0;
    while (envp && envp[base]) base++;
    int extra = (env && cJSON_IsObject(env)) ? cJSON_GetArraySize(env) : 0;
    char **merged = calloc((size_t)(base + extra + 1), sizeof(char *));
    for (int i = 0; i < base; i++) merged[i] = envp[i]; /* transfer ownership */
    int m = base;
    if (env && cJSON_IsObject(env))
    {
        cJSON *e = NULL;
        cJSON_ArrayForEach(e, env)
        {
            if (cJSON_IsString(e) && e->string && m < base + extra)
                merged[m++] = sdscatprintf(sdsempty(), "%s=%s", e->string, e->valuestring);
        }
    }
    merged[m] = NULL;
    free(envp); /* pointer array only; string ownership moved to merged */
    opts.env = merged;

    /* Sandbox: follow enable_sandbox like exec_shell, via the embedded helper. The helper execs
     * the real command, keeping the pid, so process-group kill still works. */
    sds helper_file = NULL;
    char **helper_args = NULL;
    sds helper_cmdline = NULL; /* kept alive until after uv_spawn copies argv */
    struct edc_config *conf = (struct edc_config *)conf_ptr;
    if (conf && caps->kernel_sandbox && conf->enable_sandbox)
    {
        helper_cmdline = sdsnew(command);
        for (int i = 1; i < argc; i++)
            helper_cmdline = sdscatprintf(helper_cmdline, " %s", argv[i]);
        if (edc_sandbox_helper_prepare(conf, helper_cmdline, &helper_file, &helper_args))
        {
            opts.file = helper_file;
            opts.args = helper_args;
        }
    }

    int rc = uv_spawn((uv_loop_t *)loop, &im->proc, &opts);
    /* uv_spawn copied argv/env; release our temporaries. Every merged env string is ours. */
    if (helper_file) { sdsfree(helper_file); free(helper_args); }
    if (helper_cmdline) sdsfree(helper_cmdline);
    for (int i = 0; merged[i]; i++) free(merged[i]);
    free(merged);
    if (rc != 0)
    {
        log_error("mcp stdio: uv_spawn failed: %s", uv_strerror(rc));
        uv_close((uv_handle_t *)&im->timeout, NULL);
        uv_close((uv_handle_t *)&im->stdin_pipe, NULL);
        uv_close((uv_handle_t *)&im->stdout_pipe, NULL);
        uv_close((uv_handle_t *)&im->stderr_pipe, NULL);
        free(im);
        edc_mcp_transport_base_free(t);
        return NULL;
    }
    uv_read_start((uv_stream_t *)&im->stdout_pipe, alloc_buf, on_stdout);
    uv_read_start((uv_stream_t *)&im->stderr_pipe, alloc_buf, on_stderr);
    edc_mcp_transport_set_impl(t, im, stdio_send, stdio_cancel, stdio_close);
    return t;
}
