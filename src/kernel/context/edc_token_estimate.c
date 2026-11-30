#include "edc_token_estimate.h"

#include <string.h>

#define EDC_TOKEN_MSG_OVERHEAD 8

static void est_count(const char *s, int64_t *ascii, int64_t *wide)
{
    if (!s)
        return;
    for (const unsigned char *p = (const unsigned char *)s; *p;)
    {
        if (*p < 0x80)
        {
            (*ascii)++;
            p++;
        }
        else
        {
            (*wide)++;
            p++;
            while ((*p & 0xc0) == 0x80)
                p++;
        }
    }
}

static void est_walk_values(const cJSON *node, int64_t *ascii, int64_t *wide)
{
    for (const cJSON *c = node; c; c = c->next)
    {
        if (c->string && (strcmp(c->string, "ts") == 0 || strcmp(c->string, "render") == 0 ||
                          strcmp(c->string, "id") == 0))
            continue;
        if (cJSON_IsString(c))
            est_count(c->valuestring, ascii, wide);
        else if (cJSON_IsArray(c) || cJSON_IsObject(c))
            est_walk_values(c->child, ascii, wide);
    }
}

int64_t edc_token_estimate_text(const char *s)
{
    if (!s)
        return 0;
    int64_t ascii = 0, wide = 0;
    est_count(s, &ascii, &wide);
    return ascii / 4 + wide;
}

int64_t edc_token_estimate_msg(const cJSON *msg)
{
    if (!msg)
        return 0;
    int64_t ascii = 0, wide = 0;
    est_walk_values(msg->child, &ascii, &wide);
    return EDC_TOKEN_MSG_OVERHEAD + ascii / 4 + wide;
}

int64_t edc_token_estimate_msgs(const cJSON *arr, size_t from, size_t to)
{
    if (!arr || to <= from)
        return 0;

    int64_t total = 0;
    size_t i = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr)
    {
        if (i >= to)
            break;
        if (i >= from)
            total += edc_token_estimate_msg(item);
        i++;
    }
    return total;
}
