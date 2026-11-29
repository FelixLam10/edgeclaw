#ifndef __BC_MODELS_H__
#define __BC_MODELS_H__

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

struct cJSON;

extern size_t edc_models_load(void);
extern const char *edc_models_source(void);
extern void edc_models_reset(void);

extern size_t edc_models_provider_count(void);
extern const char *edc_models_provider_id(size_t index);
extern const char *edc_models_provider_name(const char *provider_id);
extern const char *edc_models_provider_api(const char *provider_id);
extern const struct cJSON *edc_models_provider_env(const char *provider_id);

extern size_t edc_models_model_count(const char *provider_id);
extern const char *edc_models_model_id_at(const char *provider_id, size_t index);

struct edc_model_info
{
    const char *id;
    const char *name;
    int64_t context;
    int64_t output;
    bool tool_call;
    bool reasoning;
    bool attachment;
};
extern bool edc_models_model_info(const char *model_id, struct edc_model_info *out);

extern bool edc_models_provider_matches(const char *provider_id, const char *query);
extern bool edc_models_model_matches(const char *model_id, const char *query);

extern bool edc_models_is_chat_model(const char *model_id);

extern const char *edc_models_provider_env_name(const char *provider_id, size_t index);

#endif
