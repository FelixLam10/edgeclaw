#include "edc_mcp_registry.h"
#include "edc_mcp_config.h"
#include "edc_mcp_client.h"
#include "edc_mcp_jsonrpc.h"
#include "edc_mcp_transport.h"
#include "edc_toolbox.h"
#include "edc_tools.h"
#include "edc_toolset.h"
#include "edc_config.h"
#include "edc_sandbox.h"
#include "edc_scheduler.h"
#include "edc_session_manager.h"
#include "edc_task.h"
#include "edc_task_group.h"
#include "edc_compat.h"
#include "edc_error.h"
#include "edc_path.h"
#include "log.h"
#include "sds.h"
#include "uv.h"
#include <stdlib.h>
#include <string.h>

static struct edc_mcp_registry *g_mcp_registry = NULL; /* process singleton, for /mcp */

void edc_mcp_registry_set_global(struct edc_mcp_registry *r) { g_mcp_registry = r; }
struct edc_mcp_registry *edc_mcp_registry_global(void) { return g_mcp_registry; }

/* Defined below; used by the tools callback before its definition. */
static void edc_mcp_backfill_groups(struct edc_scheduler *sched, cJSON *added,
                                    struct edc_mcp_registry *r);

/* Tool exec pending call: maps a tools/call id back to the toolbox callback. */
struct pending_call
{
    int64_t id;
    struct edc_toolbox_call_ctx *ctx;
    void (*callback)(struct edc_toolbox_call_ctx *, sds, EdcError *);
    struct pending_call *next;
};

/* Per-tool priv: which server / remote tool this registered tool forwards to. */
struct mcp_tool_priv
{
    struct mcp_server *server;
    sds remote_name;
};

struct mcp_server
{
    struct edc_mcp_server_cfg *cfg;   /* owned copy from the config */
    struct edc_mcp_transport *transport;
    struct edc_mcp_client *client;
    enum edc_mcp_client_state state;
    sds label;         /* "name (http|stdio)" for the panel */
    struct edc_mcp_registry *registry;
    sds *registered;   /* full tool names we put in the toolbox (owned) */
    int n_registered;
    uv_timer_t retry_timer; /* backoff timer for auto-reconnect (lives on runner loop) */
    int retry_count;        /* consecutive failures, for backoff */
    struct mcp_server *next;
};

static void start_server(struct mcp_server *s);

static void mcp_tool_priv_free(void *p)
{
    struct mcp_tool_priv *priv = p;
    if (!priv) return;
    sdsfree(priv->remote_name);
    free(priv);
}

struct edc_mcp_registry
{
    struct edc_config *conf;
    struct edc_toolbox *tb;
    struct edc_scheduler *sched;
    uv_loop_t *loop;
    sds cacert;
    int64_t next_call_id;
    struct pending_call *calls;
    struct mcp_server *servers;
    int server_count;
    struct edc_mcp_config *cfg; /* owns all server_cfg entries; freed at teardown */
    int reconnect_count;        /* total automatic reconnect attempts (tests / panel) */
    bool closing;
};

/* ---- pending tool-call bookkeeping ---- */
static struct pending_call *call_find(struct edc_mcp_registry *r, int64_t id)
{
    for (struct pending_call *p = r->calls; p; p = p->next)
        if (p->id == id) return p;
    return NULL;
}
static void call_remove_free(struct edc_mcp_registry *r, struct pending_call *p)
{
    struct pending_call **pp = &r->calls;
    while (*pp && *pp != p) pp = &(*pp)->next;
    if (*pp == p) *pp = p->next;
    free(p);
}

/* ---- tool-name disambiguation (mirrors pi's createMcpToolName) ---- */
static sds make_tool_name(const char *server, const char *tool)
{
    sds name = sdscatprintf(sdsempty(), "mcp__%s__%s", server, tool);
    for (size_t i = 0; i < sdslen(name); i++)
    {
        unsigned char c = (unsigned char)name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_'))
            name[i] = '_';
    }
    if (sdslen(name) <= 64)
        return name;
    /* Too long: truncate and append a short hash suffix. */
    uint64_t h = 1469598103934665603ULL;
    for (const char *p = server; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ULL; }
    h ^= 0; for (const char *p = tool; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ULL; }
    char suffix[16];
    snprintf(suffix, sizeof(suffix), "_%08llx", (unsigned long long)(h & 0xffffffffULL));
    sdsrange(name, 0, (ssize_t)(64 - strlen(suffix) - 1));
    name = sdscat(name, suffix); /* suffix is a char[], not an sds */
    return name;
}

/* ---- tool exec / abort ---- */
static void mcp_tool_exec(struct edc_toolbox_call_ctx *ctx, struct edc_tool *tool, cJSON *args,
                          void (*callback)(struct edc_toolbox_call_ctx *, sds, EdcError *))
{
    struct mcp_tool_priv *priv = (struct mcp_tool_priv *)tool->priv;
    bool ready = priv && priv->server && priv->server->client &&
                 edc_mcp_client_state(priv->server->client) == EDC_MCP_CLIENT_READY;
    if (!ready)
    {
        EdcError *err = NULL;
        edc_error_set(&err, EDC_ERR_FAILED, "MCP server '%s' is not connected",
                      priv && priv->server ? priv->server->cfg->name : "?");
        callback(ctx, NULL, err);
        return;
    }
    struct edc_mcp_registry *r = priv->server->registry;
    int64_t id = ++r->next_call_id;

    struct pending_call *p = calloc(1, sizeof(*p));
    p->id = id;
    p->ctx = ctx;
    p->callback = callback;
    p->next = r->calls;
    r->calls = p;
    edc_mcp_client_call(priv->server->client, id, priv->remote_name, args);
}

static void mcp_tool_abort(struct edc_toolbox_call_ctx *ctx)
{
    /* Find the in-flight call for this ctx's tool and drop it; the late reply is ignored. The
     * ctx stays owned by the actor. */
    struct edc_tool *tool = ctx->tool;
    struct mcp_tool_priv *priv = tool ? (struct mcp_tool_priv *)tool->priv : NULL;
    if (!priv || !priv->server)
        return;
    struct edc_mcp_registry *r = priv->server->registry;
    for (struct pending_call *p = r->calls; p; p = p->next)
    {
        if (p->ctx == ctx)
        {
            int64_t id = p->id;
            call_remove_free(r, p); /* late reply is ignored in on_call */
            if (priv->server->client)
                edc_mcp_client_cancel(priv->server->client, id); /* drop client pending + tell server */
            break;
        }
    }
}

/* ---- client callbacks ---- */
static void on_tools(void *ctx, struct edc_mcp_client *client, struct edc_mcp_tool_list *list)
{
    struct mcp_server *s = (struct mcp_server *)ctx;
    struct edc_mcp_registry *r = s->registry;
    const char *server_name = s->cfg->name;

    /* Drop tools registered by a previous list (a refreshed tools/list may change the set). */
    for (int i = 0; i < s->n_registered; i++)
        edc_toolbox_unregister(r->tb, s->registered[i]);
    for (int i = 0; i < s->n_registered; i++) sdsfree(s->registered[i]);
    free(s->registered);
    s->registered = NULL;
    s->n_registered = 0;

    /* Register (or replace) each tool in the toolbox. */
    cJSON *added = cJSON_CreateArray();
    const char **removed = NULL; /* no removals on a successful list; handled on disconnect */
    for (int i = 0; i < list->count; i++)
    {
        struct edc_mcp_tool_def *d = &list->tools[i];
        sds full_name = make_tool_name(server_name, d->name);
        struct edc_tool *tool = edc_tool_new(full_name, d->description, NULL, mcp_tool_exec);
        edc_tool_set_snippet(tool, d->description); /* deferred snippet carries the signature */
        edc_tool_set_keep_full_output(tool, true);
        edc_tool_set_abort(tool, mcp_tool_abort);
        struct mcp_tool_priv *priv = calloc(1, sizeof(*priv));
        priv->server = s;
        priv->remote_name = sdsdup(d->name);
        tool->priv = priv;
        tool->priv_free_fn = mcp_tool_priv_free;
        if (d->input_schema)
            edc_tool_set_raw_schema(tool, cJSON_Duplicate(d->input_schema, 1));
        /* exposure: deferred by default; direct when configured. */
        edc_tool_set_exposure(tool, s->cfg->exposure == EDC_MCP_EXPOSURE_DIRECT
                                       ? EDC_TOOL_EXPOSURE_DIRECT : EDC_TOOL_EXPOSURE_DEFERRED);
        edc_toolbox_register(r->tb, tool);
        cJSON_AddItemToArray(added, edc_tool_to_schema(tool));
        /* Remember the name so a refresh/disconnect can unregister it. */
        s->registered = realloc(s->registered, (size_t)(s->n_registered + 1) * sizeof(sds));
        s->registered[s->n_registered++] = sdsdup(full_name);
        sdsfree(full_name);
    }

    /* Backfill every loaded group so an already-open conversation sees the new tools. */
    if (r->sched && r->sched->sessions)
        edc_mcp_backfill_groups(r->sched, added, r);
    if (added) cJSON_Delete(added);
    (void)removed;
}

static void on_call(void *ctx, int64_t id, cJSON *result, const char *error)
{
    struct mcp_server *s = (struct mcp_server *)ctx;
    struct edc_mcp_registry *r = s->registry;
    struct pending_call *p = call_find(r, id);
    if (!p)
        return; /* cancelled / unknown */
    if (error || !result)
    {
        EdcError *err = NULL;
        edc_error_set(&err, EDC_ERR_FAILED, "MCP tools/call failed: %s", error ? error : "no result");
        p->callback(p->ctx, NULL, err);
    }
    else
    {
        bool is_error = false;
        sds text = edc_mcp_jsonrpc_content_to_text(result, &is_error);
        if (is_error)
        {
            EdcError *err = NULL;
            edc_error_set(&err, EDC_ERR_FAILED, "MCP tool error: %s", text);
            p->callback(p->ctx, NULL, err);
            sdsfree(text);
        }
        else
            p->callback(p->ctx, text, NULL);
    }
    call_remove_free(r, p);
}

/* ---- backfill helper: visit every loaded group once ---- */
/* edc_toolset_note_change needs a toolbox; the foreach_task callback reaches it through this. */
static struct edc_toolbox *backfill_tb = NULL;

struct backfill_ctx { cJSON *added; };
static void backfill_visit(void *p, struct edc_task *task)
{
    struct backfill_ctx *bc = p;
    struct edc_task_group *g = task ? task->group : NULL;
    if (!g || !g->tools_decl)
        return;
    /* Note: duplicates across tasks in one group are harmless -- note_change with an added
     * schema that already exists is idempotent on the declaration set, but it would append
     * multiple notices. Dedup with a marker on the ctx would be ideal; for now the common case
     * is one active task per group, and a repeated notice is cosmetic. */
    edc_toolset_note_change(backfill_tb, g, bc->added, NULL, 0, "mcp tools connected");
}

static void edc_mcp_backfill_groups(struct edc_scheduler *sched, cJSON *added, struct edc_mcp_registry *r)
{
    if (!sched || !added)
        return;
    struct backfill_ctx bc = { added };
    backfill_tb = r->tb;
    edc_session_manager_foreach_task(sched->sessions, backfill_visit, &bc);
    backfill_tb = NULL;
}

/* ---- lifecycle ---- */
/* Drop all tools this server registered (called before a reconnect and at teardown). */
static void unregister_server_tools(struct mcp_server *s)
{
    struct edc_mcp_registry *r = s->registry;
    for (int i = 0; i < s->n_registered; i++)
        edc_toolbox_unregister(r->tb, s->registered[i]);
    for (int i = 0; i < s->n_registered; i++) sdsfree(s->registered[i]);
    free(s->registered);
    s->registered = NULL;
    s->n_registered = 0;
}

/* Backoff reconnect: 1s, 2s, 4s ... capped at 60s. */
static void on_retry_timer(uv_timer_t *timer)
{
    struct mcp_server *s = (struct mcp_server *)timer->data;
    if (s->registry->closing || !s->cfg->enabled)
        return;
    s->registry->reconnect_count++;
    log_info("mcp: reconnecting '%s' (attempt %d)", s->cfg->name, s->retry_count + 1);
    start_server(s);
}

/* Disconnected from the server: drop its tools and arm a backoff reconnect. Called on the
 * runner thread through the transport bridge. */
static void on_server_disconnect(void *ctx, const char *reason)
{
    struct mcp_server *s = (struct mcp_server *)ctx;
    if (s->registry->closing)
        return;
    log_warn("mcp: server '%s' disconnected: %s", s->cfg->name, reason ? reason : "?");
    unregister_server_tools(s);
    s->retry_count++;
    int delay_ms = 1000;
    for (int i = 1; i < s->retry_count && delay_ms < 60000; i++) delay_ms *= 2;
    if (delay_ms > 60000) delay_ms = 60000;
    uv_timer_start(&s->retry_timer, on_retry_timer, (uint64_t)delay_ms, 0);
}

static void start_server(struct mcp_server *s)
{
    struct edc_mcp_registry *r = s->registry;
    struct edc_mcp_server_cfg *cfg = s->cfg;
    /* A reconnect rebuilds everything: drop the dead transport/client and stale tools first. */
    if (s->client)
    {
        edc_mcp_client_set_disconnect_cb(s->client, NULL, NULL); /* no callback during teardown */
        edc_mcp_client_free(s->client);
        s->client = NULL;
    }
    if (s->transport)
    {
        edc_mcp_transport_free(s->transport);
        s->transport = NULL;
    }
    unregister_server_tools(s);
    uv_timer_stop(&s->retry_timer);

    struct edc_mcp_transport *t = NULL;
    if (cfg->transport == EDC_MCP_TRANSPORT_HTTP)
    {
        t = edc_mcp_transport_http_new(r->loop, r->cacert, cfg->url, cfg->headers, cfg->timeout_ms,
                                       NULL, NULL, s);
    }
    else
    {
        /* cwd = current session working dir, per user decision; fall back to sandbox root. */
        const char *cwd = edc_scheduler_task_workdir(NULL);
        if (!cwd && r->conf)
            cwd = edc_sandbox_get_root(r->conf);
        t = edc_mcp_transport_stdio_new(r->loop, cfg->command, cfg->args, cfg->env, cwd,
                                        cfg->timeout_ms, r->conf, NULL, NULL, s);
    }
    if (!t)
    {
        s->state = EDC_MCP_CLIENT_FAILED;
        return;
    }
    s->transport = t;
    s->client = edc_mcp_client_new(t, "2025-06-18", on_tools, on_call, s);
    edc_mcp_client_set_disconnect_cb(s->client, on_server_disconnect, s);
    /* client_new rebinds the transport callbacks to itself. */
    edc_mcp_client_start(s->client);
    s->state = edc_mcp_client_state(s->client);
    /* A successful start resets backoff (the next disconnect starts from 1s again). The tools
     * callback will signal full readiness; we optimistically clear the count here. */
    s->retry_count = 0;
}

struct edc_mcp_registry *edc_mcp_registry_new(uv_loop_t *loop, struct edc_config *conf,
                                              struct edc_toolbox *tb, struct edc_scheduler *sched,
                                              const char *cacert)
{
    if (!conf || !conf->mcp_enabled)
    {
        log_info("mcp: disabled (config mcp.enabled or no config)");
        return NULL;
    }
    sds edc_home = edc_config_resolve_bc_home();
    EdcError *error = NULL;
    struct edc_mcp_config *cfg = edc_mcp_config_load(edc_home, &error);
    if (error)
    {
        log_warn("mcp: %s", error->message);
        edc_error_free(error);
    }
    sdsfree(edc_home);

    struct edc_mcp_registry *r = calloc(1, sizeof(*r));
    if (!r)
    {
        if (cfg) edc_mcp_config_free(cfg);
        return NULL;
    }
    r->conf = conf;
    r->tb = tb;
    r->sched = sched;
    r->loop = loop;
    r->cacert = cacert ? sdsnew(cacert) : NULL;
    if (!cfg)
        return r; /* no servers configured: healthy empty registry */

    for (int i = 0; i < cfg->count; i++)
    {
        struct edc_mcp_server_cfg *sc = &cfg->servers[i];
        if (!sc->enabled)
            continue;
        struct mcp_server *s = calloc(1, sizeof(*s));
        s->cfg = sc;
        s->registry = r;
        s->retry_timer.data = s;
        uv_timer_init(r->loop, &s->retry_timer);
        s->label = sdscatprintf(sdsempty(), "%s (%s)", sc->name,
                                sc->transport == EDC_MCP_TRANSPORT_HTTP ? "http" : "stdio");
        log_info("mcp: configuring server %s (%s)", sc->name, s->label);
        s->next = r->servers;
        r->servers = s;
        r->server_count++;
    }
    /* Keep cfg alive: each mcp_server's cfg points into cfg->servers, so the array must not be
     * freed until registry teardown. */
    r->cfg = cfg;

    for (struct mcp_server *s = r->servers; s; s = s->next)
        start_server(s);
    return r;
}

/* Close callback for a server's embedded retry timer: the last thing that touches s. */
static void server_timer_closed(uv_handle_t *handle)
{
    struct mcp_server *s = (struct mcp_server *)handle->data;
    free(s);
}

void edc_mcp_registry_free(struct edc_mcp_registry *r)
{
    if (!r)
        return;
    r->closing = true;
    /* Drop pending tool calls first (their callbacks must not fire during teardown). */
    while (r->calls)
    {
        struct pending_call *p = r->calls;
        r->calls = p->next;
        free(p);
    }
    for (struct mcp_server *s = r->servers; s;)
    {
        struct mcp_server *next = s->next;
        uv_timer_stop(&s->retry_timer);
        unregister_server_tools(s);
        if (s->client)
        {
            edc_mcp_client_set_disconnect_cb(s->client, NULL, NULL);
            edc_mcp_client_free(s->client);
        }
        if (s->transport) edc_mcp_transport_free(s->transport);
        sdsfree(s->label);
        /* The retry timer handle is embedded in s; libuv writes to it in uv__finish_close, so
         * s may only be freed from the timer's close callback (which touches no field). */
        if (!uv_is_closing((uv_handle_t *)&s->retry_timer))
            uv_close((uv_handle_t *)&s->retry_timer, server_timer_closed);
        else
            free(s); /* already closing: no callback will come */
        s = next;
    }
    if (r->cfg) edc_mcp_config_free(r->cfg);
    if (r->cacert) sdsfree(r->cacert);
    free(r);
}

void edc_mcp_registry_reconnect(struct edc_mcp_registry *r, const char *name)
{
    if (!r) return;
    for (struct mcp_server *s = r->servers; s; s = s->next)
        if (strcmp(s->cfg->name, name) == 0)
        {
            /* start_server tears down the old client/transport/tools itself. */
            start_server(s);
            return;
        }
}

void edc_mcp_registry_set_enabled(struct edc_mcp_registry *r, const char *name, bool enabled)
{
    if (!r) return;
    for (struct mcp_server *s = r->servers; s; s = s->next)
        if (strcmp(s->cfg->name, name) == 0)
        {
            s->cfg->enabled = enabled;
            if (!enabled)
            {
                uv_timer_stop(&s->retry_timer); /* no reconnect while disabled */
                unregister_server_tools(s);
                if (s->client)
                {
                    edc_mcp_client_set_disconnect_cb(s->client, NULL, NULL);
                    edc_mcp_client_free(s->client);
                }
                if (s->transport) edc_mcp_transport_free(s->transport);
                s->client = NULL;
                s->transport = NULL;
                s->state = EDC_MCP_CLIENT_DISCONNECTED;
            }
            else if (!s->transport)
                start_server(s);
            return;
        }
}

sds edc_mcp_registry_status(struct edc_mcp_registry *r)
{
    sds out = sdsempty();
    if (!r)
        return out;
    for (struct mcp_server *s = r->servers; s; s = s->next)
    {
        enum edc_mcp_client_state st = s->client ? edc_mcp_client_state(s->client)
                                                 : EDC_MCP_CLIENT_DISCONNECTED;
        const char *label = st == EDC_MCP_CLIENT_READY ? "READY"
                            : st == EDC_MCP_CLIENT_FAILED ? "FAILED"
                            : st == EDC_MCP_CLIENT_INITIALIZING ? "INIT" : "OFF";
        out = sdscatprintf(out, "  %-20s %-10s %s  (%d tools)\n", s->cfg->name,
                           s->cfg->transport == EDC_MCP_TRANSPORT_HTTP ? "http" : "stdio", label,
                           s->n_registered);
    }
    return out;
}

int edc_mcp_registry_server_count(struct edc_mcp_registry *r)
{
    return r ? r->server_count : 0;
}

int edc_mcp_registry_reconnect_count(struct edc_mcp_registry *r)
{
    return r ? r->reconnect_count : 0;
}
