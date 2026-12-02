/* `/mcp` command coverage: drive every subcommand branch of edc_commands_handle_mcp through
 * the real command parser + dispatcher. Reply delivery is a no-op (to.channel_actor = NULL),
 * so this exercises the handler's own code paths without needing a channel actor harness. */

#include "edc_commands.h"
#include "edc_config.h"
#include "edc_mcp_registry.h"
#include "edc_scheduler.h"
#include "edc_session_manager.h"
#include "edc_channel_actor.h"
#include "sds.h"
#include "test_fs_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int passed = 0, failed = 0;
#define CHECK(c, m) do { if (c) { passed++; } else { fprintf(stderr, "FAIL: %s\n", m); failed++; } } while (0)

static bool drive(struct edc_config *cfg, struct edc_session_manager *sm, struct edc_scheduler *sched,
                  const char *line)
{
    struct edc_channel_message *cm =
        edc_channel_message_new(edc_channel_adapter, EDC_CHANNEL_MESSAGE_USER_TYPE, sdsnew(line));
    bool ok = edc_commands_handler(cfg, sm, sched, (struct edc_reply_to){.type = cm->type}, cm);
    edc_channel_message_free(cm);
    return ok;
}

int main(void)
{
    setbuf(stdout, NULL);
    printf("test_commands_mcp\n");
    /* No store needed: /mcp handler only reads config/registry, never the session store. */
    const char *ws = "/tmp";
    struct edc_config *cfg = calloc(1, sizeof(*cfg));
    cfg->workspace = sdsnew(ws);
    cfg->mcp_enabled = true; /* registry_new needs this or it short-circuits to NULL */
    struct edc_session_manager *sm = edc_session_manager_new(cfg);
    struct edc_scheduler *sched = edc_scheduler_new(cfg);

    /* No registry: bare /mcp and /mcp list still work (status = NULL -> "no servers"). */
    edc_mcp_registry_set_global(NULL);
    CHECK(drive(cfg, sm, sched, "/mcp"), "bare /mcp handled with no registry");
    CHECK(drive(cfg, sm, sched, "/mcp list"), "/mcp list handled with no registry");
    /* Subcommands with no registry hit the !r branch. */
    CHECK(drive(cfg, sm, sched, "/mcp reconnect foo"), "reconnect with no registry");
    CHECK(drive(cfg, sm, sched, "/mcp disable foo"), "disable with no registry");
    CHECK(drive(cfg, sm, sched, "/mcp enable foo"), "enable with no registry");
    CHECK(drive(cfg, sm, sched, "/mcp reconnect"), "missing name handled");
    CHECK(drive(cfg, sm, sched, "/mcp bogus foo"), "unknown subcommand handled");

    /* A real registry with no matching server: exercises reconnect/disable/enable dispatch
     * (the lookup loop runs; nothing matches, but the branches execute). */
    uv_loop_t loop;
    uv_loop_init(&loop);
    struct edc_mcp_registry *r = edc_mcp_registry_new(&loop, cfg, NULL, NULL, NULL);
    edc_mcp_registry_set_global(r);
    if (r)
    {
        CHECK(drive(cfg, sm, sched, "/mcp list"), "/mcp list with registry");
        CHECK(drive(cfg, sm, sched, "/mcp reconnect nosuch"), "reconnect dispatch");
        CHECK(drive(cfg, sm, sched, "/mcp disable nosuch"), "disable dispatch");
        CHECK(drive(cfg, sm, sched, "/mcp enable nosuch"), "enable dispatch");
        CHECK(drive(cfg, sm, sched, "/mcp unknown nosuch"), "unknown with registry");
    }
    edc_mcp_registry_set_global(NULL);
    if (r) edc_mcp_registry_free(r);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);

    edc_scheduler_free(sched);
    edc_session_manager_free(sm);
    edc_config_free(cfg);
    printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
