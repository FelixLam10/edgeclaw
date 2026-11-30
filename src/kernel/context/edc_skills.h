#ifndef __BC_SKILLS_H__
#define __BC_SKILLS_H__

#include "sds.h"
#include "utarray.h"
#include "uthash.h"
#include <stdbool.h>

struct edc_config;

struct edc_skill_meta_entry
{
    sds key;
    sds value;
    UT_hash_handle hh;
};

struct edc_skill
{
    sds name;
    struct edc_skill_meta_entry *meta;
    sds content;
    sds source;
    sds location;
    sds *shadowed;
    bool model_invocable;
};

extern void edc_skill_free(struct edc_skill *skill);

extern UT_array *edc_skills_load(const char *dir_path, const struct edc_config *conf);

extern UT_array *edc_skills_load_roots(const UT_array *roots, const struct edc_config *conf);

#endif
