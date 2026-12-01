/* First-run wizard config: the persisted `onboarded` flag and the context-window writer.
 *
 * The write path is exercised for real: edc_init_env(home, true) creates config.json,
 * the writers mutate it, and edc_config_load(home) reads it back the way startup does. */

#include "edc_config.h"
#include "edc_init_env.h"
#include <cJSON.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "test_fs_util.h"

static int passed = 0;
static int failed = 0;

#define T_CHECK(cond, msg)                                                                                             \
    do                                                                                                                 \
    {                                                                                                                  \
        if (cond)                                                                                                      \
            passed++;                                                                                                  \
        else                                                                                                           \
        {                                                                                                              \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);                                              \
            failed++;                                                                                                  \
        }                                                                                                              \
    } while (0)

static bool file_has_key(const char *home, const char *key)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/config.json", home);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = 0;
    fclose(f);
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    return strstr(buf, pat) != NULL;
}

int main(void)
{
    /* The secret module (api_key encryption) refuses to run without a key when there is
     * no terminal; the same variable the other config tests set. */
    setenv("EDGECLAW_MASTER_KEY", "0123456789abcdef0123456789abcdef", 1);

    char home[1024];


    test_tmp_template(home, sizeof(home), "edc_onboarded");
    if (!mkdtemp(home))
    {
        fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }

    T_CHECK(edc_init_env(home, true), "edc_init_env creates config.json");

    /* A fresh config is NOT onboarded. */
    struct edc_config *cfg = edc_config_load(home);
    T_CHECK(cfg != NULL, "config loads");
    T_CHECK(cfg && !cfg->onboarded, "fresh config => onboarded = false");
    /* Automatic session-memo extraction is opt-in: a fresh config leaves it OFF. */
    T_CHECK(cfg && !cfg->memo_extract, "fresh config => memo_extract = false (opt-in default off)");
    /* MCP client is on by default (config.json `mcp.enabled` may turn it off). */
    T_CHECK(cfg && cfg->mcp_enabled, "fresh config => mcp_enabled = true");
    edc_config_free(cfg);

    /* set_onboarded persists AND updates the live config. */
    cfg = edc_config_load(home);
    T_CHECK(cfg != NULL, "config reloads");
    T_CHECK(cfg && edc_config_set_onboarded(cfg, true), "set_onboarded(true) succeeds");
    T_CHECK(cfg && cfg->onboarded, "the live config was updated");
    edc_config_free(cfg);
    T_CHECK(file_has_key(home, "onboarded"), "the key was written to config.json");
    cfg = edc_config_load(home);
    T_CHECK(cfg && cfg->onboarded, "reload => onboarded = true");
    edc_config_free(cfg);

    /* context_window writer: positive only, preserving other keys. */
    T_CHECK(!edc_config_update_context_window(home, 0), "context_window <= 0 is refused");
    T_CHECK(edc_config_update_context_window(home, 12345), "context_window(12345) succeeds");
    cfg = edc_config_load(home);
    T_CHECK(cfg && cfg->context_window == 12345, "reload => context_window = 12345");
    T_CHECK(cfg && cfg->llm_api_conf.api_url && cfg->llm_api_conf.api_url[0],
            "other keys survive the edit (api_url still set)");
    edc_config_free(cfg);

    /* mcp.enabled: an explicit false in config.json turns the MCP master switch off. */
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/config.json", home);
        FILE *f = fopen(path, "rb");
        T_CHECK(f != NULL, "config.json openable for mcp.enabled edit");
        if (f)
        {
            char buf[16384];
            size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            buf[n] = '\0';
            fclose(f);
            cJSON *doc = cJSON_Parse(buf);
            T_CHECK(doc != NULL, "config.json parses as JSON");
            if (doc)
            {
                cJSON *mcp = cJSON_AddObjectToObject(doc, "mcp");
                cJSON_AddFalseToObject(mcp, "enabled");
                char *rendered = cJSON_Print(doc);
                f = fopen(path, "wb");
                if (f) { fputs(rendered, f); fclose(f); }
                cJSON_free(rendered);
                cJSON_Delete(doc);
            }
        }
        cfg = edc_config_load(home);
        T_CHECK(cfg && !cfg->mcp_enabled, "mcp.enabled=false honoured");
        edc_config_free(cfg);
    }

    printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
