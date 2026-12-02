/* test_mcp_config: user-level ~/.edgeclaw/mcp.json parsing, $VAR expansion and validation. */

#include "edc_mcp_config.h"
#include "edc_error.h"
#include "test_fs_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int g_pass = 0, g_fail = 0;
#define TEST(name) printf("\n-- %s\n", name)
#define CHECK(cond, ...) do { \
    if (!(cond)) { fprintf(stderr, "    FAIL: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); g_fail++; } \
    else { printf("    ok: "); printf(__VA_ARGS__); printf("\n"); g_pass++; } \
} while (0)

static char g_dir[512];

static void write_mcp(const char *json)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/mcp.json", g_dir);
    FILE *f = fopen(path, "wb");
    if (f)
    {
        fputs(json, f);
        fclose(f);
    }
}

static void remove_mcp(void)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/mcp.json", g_dir);
    remove(path);
}

static void test_missing_file()
{
    TEST("a missing mcp.json is not an error");
    remove_mcp();
    EdcError *error = NULL;
    struct edc_mcp_config *cfg = edc_mcp_config_load(g_dir, &error);
    CHECK(cfg == NULL && error == NULL, "NULL config, no error");

    /* An empty mcpServers object loads as a valid, empty config. */
    write_mcp("{\"mcpServers\":{}}");
    cfg = edc_mcp_config_load(g_dir, &error);
    CHECK(cfg != NULL && cfg->count == 0, "empty mcpServers => valid empty config");
    if (cfg) edc_mcp_config_free(cfg);
    remove_mcp();
}

static void test_expand_env()
{
    TEST("$VAR / ${VAR} expansion");
    setenv("EDC_MCP_TEST_TOKEN", "s3cr3t", 1);
    unsetenv("EDC_MCP_TEST_MISSING");

    EdcError *error = NULL;
    sds v = edc_mcp_expand_env("Bearer $EDC_MCP_TEST_TOKEN", &error);
    CHECK(v && strcmp(v, "Bearer s3cr3t") == 0, "plain $VAR expanded: '%s'", v ? v : "(null)");
    sdsfree(v);

    v = edc_mcp_expand_env("${EDC_MCP_TEST_TOKEN}-x", &error);
    CHECK(v && strcmp(v, "s3cr3t-x") == 0, "${VAR} expanded: '%s'", v ? v : "(null)");
    sdsfree(v);

    v = edc_mcp_expand_env("$100 and a $", &error);
    CHECK(v && strcmp(v, "$100 and a $") == 0, "literal $ kept: '%s'", v ? v : "(null)");
    sdsfree(v);

    v = edc_mcp_expand_env("key=$EDC_MCP_TEST_MISSING", &error);
    CHECK(v == NULL && error != NULL, "missing variable is an error");
    CHECK(strstr(error->message, "EDC_MCP_TEST_MISSING") != NULL, "error names the variable: %s", error->message);
    edc_error_free(error); error = NULL;

    /* Variable names may contain digits/underscores; multiple and adjacent vars expand; an
     * unterminated ${...} and NULL input are handled without crashing. */
    setenv("EDC_MCP_V1_X", "A", 1);
    setenv("EDC_MCP_V2", "B", 1);
    v = edc_mcp_expand_env("$EDC_MCP_V1_X${EDC_MCP_V2}", &error);
    CHECK(v && strcmp(v, "AB") == 0, "adjacent vars expanded: '%s'", v ? v : "(null)");
    sdsfree(v);
    v = edc_mcp_expand_env("${EDC_MCP_V1_X", &error);
    CHECK(v && strcmp(v, "${EDC_MCP_V1_X") == 0, "unterminated ${ kept literal: '%s'", v ? v : "(null)");
    sdsfree(v);
    v = edc_mcp_expand_env("${}", &error);
    CHECK(v && strcmp(v, "${}") == 0, "empty ${} kept literal: '%s'", v ? v : "(null)");
    sdsfree(v);
    v = edc_mcp_expand_env(NULL, &error);
    CHECK(v && sdslen(v) == 0, "NULL input => empty string");
    sdsfree(v);
    /* '$-' is not a variable name start: the '$' stays literal. */
    v = edc_mcp_expand_env("$-X", &error);
    CHECK(v && strcmp(v, "$-X") == 0, "$- stays literal: '%s'", v ? v : "(null)");
    sdsfree(v);
    setenv("1INVALID", "nope", 1);
    v = edc_mcp_expand_env("$1INVALID", &error);
    CHECK(v && strcmp(v, "$1INVALID") == 0, "digit-leading name is literal: '%s'", v ? v : "(null)");
    sdsfree(v);
}

static void test_http_and_stdio()
{
    TEST("parse HTTP and stdio servers with env expansion");
    setenv("EDC_MCP_TEST_TOKEN", "s3cr3t", 1);
    write_mcp("{"
        "\"mcpServers\":{"
        "  \"obsidian\":{\"url\":\"https://mcp.example.com/mcp\","
        "     \"headers\":{\"Authorization\":\"Bearer $EDC_MCP_TEST_TOKEN\"},"
        "     \"timeout_ms\":20000,\"exposure\":\"direct\"},"
        "  \"local\":{\"command\":\"node\",\"args\":[\"server.js\",\"--port\",\"${EDC_MCP_TEST_TOKEN}\"],"
        "     \"env\":{\"DEBUG\":\"1\"},\"enabled\":false}"
        "}}"
    "}");
    EdcError *error = NULL;
    struct edc_mcp_config *cfg = edc_mcp_config_load(g_dir, &error);
    CHECK(cfg != NULL && cfg->count == 2, "two servers parsed (err=%s)", error ? error->message : "-");
    if (!cfg)
        return;
    struct edc_mcp_server_cfg *http = &cfg->servers[0];
    struct edc_mcp_server_cfg *stdio = &cfg->servers[1];
    CHECK(strcmp(http->name, "obsidian") == 0 && http->transport == EDC_MCP_TRANSPORT_HTTP,
          "first server is HTTP");
    CHECK(strcmp(http->url, "https://mcp.example.com/mcp") == 0, "url parsed");
    CHECK(http->timeout_ms == 20000 && http->exposure == EDC_MCP_EXPOSURE_DIRECT, "timeout/exposure parsed");
    cJSON *auth = cJSON_GetObjectItem(http->headers, "Authorization");
    CHECK(auth && strcmp(auth->valuestring, "Bearer s3cr3t") == 0, "header $VAR expanded: %s",
          auth ? auth->valuestring : "(null)");
    CHECK(strcmp(stdio->name, "local") == 0 && stdio->transport == EDC_MCP_TRANSPORT_STDIO,
          "second server is stdio");
    CHECK(strcmp(stdio->command, "node") == 0, "command parsed");
    CHECK(cJSON_GetArraySize(stdio->args) == 3, "three args");
    cJSON *port = cJSON_GetArrayItem(stdio->args, 2);
    CHECK(port && strcmp(port->valuestring, "s3cr3t") == 0, "arg ${VAR} expanded");
    CHECK(!stdio->enabled, "enabled=false honoured");
    CHECK(stdio->exposure == EDC_MCP_EXPOSURE_DEFERRED, "default exposure is deferred");
    edc_mcp_config_free(cfg);
}

static void test_invalid()
{
    TEST("invalid configurations are rejected with an error");
    /* Both url and command. */
    write_mcp("{\"mcpServers\":{\"x\":{\"url\":\"https://x\",\"command\":\"node\"}}}");
    EdcError *error = NULL;
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "both transports rejected");
    if (error) { edc_error_free(error); error = NULL; }

    /* Neither. */
    write_mcp("{\"mcpServers\":{\"x\":{\"timeout_ms\":1000}}}");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "no transport rejected");
    if (error) { edc_error_free(error); error = NULL; }

    /* Bad exposure. */
    write_mcp("{\"mcpServers\":{\"x\":{\"url\":\"https://x\",\"exposure\":\"magic\"}}}");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "unknown exposure rejected");
    if (error) { edc_error_free(error); error = NULL; }

    /* Missing mcpServers key. */
    write_mcp("{\"foo\":1}");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "missing mcpServers rejected");
    if (error) { edc_error_free(error); error = NULL; }

    /* Malformed JSON. */
    write_mcp("{not json");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "malformed JSON rejected");
    if (error) { edc_error_free(error); error = NULL; }

    /* Wrong field types. */
    write_mcp("{\"mcpServers\":{\"x\":{\"url\":\"https://x\",\"headers\":[]}}}");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "headers must be object");
    if (error) { edc_error_free(error); error = NULL; }
    write_mcp("{\"mcpServers\":{\"x\":{\"command\":\"node\",\"args\":{}}}}");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "args must be array");
    if (error) { edc_error_free(error); error = NULL; }
    write_mcp("{\"mcpServers\":{\"x\":{\"command\":\"node\",\"args\":[1,2]}}}");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "args must be strings");
    if (error) { edc_error_free(error); error = NULL; }
    write_mcp("{\"mcpServers\":{\"x\":{\"command\":\"node\",\"env\":[]}}}");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "env must be object");
    if (error) { edc_error_free(error); error = NULL; }
    write_mcp("{\"mcpServers\":{\"x\":{\"url\":42}}}");
    CHECK(edc_mcp_config_load(g_dir, &error) == NULL && error != NULL, "url must be string");
    if (error) { edc_error_free(error); error = NULL; }

    /* Valid field variants: enabled:false, direct exposure, bad timeout falls back to default. */
    write_mcp("{\"mcpServers\":{\"off\":{\"url\":\"https://x\",\"enabled\":false,"
              "\"exposure\":\"direct\",\"timeout_ms\":-5}}}");
    struct edc_mcp_config *cfg = edc_mcp_config_load(g_dir, &error);
    CHECK(cfg != NULL && cfg->count == 1, "valid config with variants loads");
    if (cfg)
    {
        CHECK(!cfg->servers[0].enabled, "enabled:false honoured");
        CHECK(cfg->servers[0].exposure == EDC_MCP_EXPOSURE_DIRECT, "exposure:direct honoured");
        CHECK(cfg->servers[0].timeout_ms == 15000, "negative timeout falls back to default");
        edc_mcp_config_free(cfg);
    }
}

int main(void)
{
    setbuf(stdout, NULL);
    printf("test_mcp_config\n");
    const char *tmp = getenv("TEST_TMPDIR");
    if (!tmp || !*tmp)
        tmp = "/tmp";
    snprintf(g_dir, sizeof(g_dir), "%s/ec-mcpcfg-XXXXXX", tmp);
    if (!mkdtemp(g_dir))
    {
        perror("mkdtemp");
        return 1;
    }
    test_missing_file();
    test_expand_env();
    test_http_and_stdio();
    test_invalid();
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_dir);
    if (test_sh(cmd) != 0)
        fprintf(stderr, "(warning: could not clean %s)\n", g_dir);
    printf("\n=== %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
