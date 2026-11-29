#ifndef __EDC_UPDATE_SERVICE_H__
#define __EDC_UPDATE_SERVICE_H__

#include <stdbool.h>
#include <stdint.h>

#include <uv.h>

#include "sds.h"

struct edc_update_service;

/* First check at launch, then every EDC_UPDATE_POLL_INTERVAL_MS while running. Not a scheduler
 * service: its worker needs its own loop for the HTTPS round trip, and blocking the UI or actor
 * loop would freeze the interface for a network timeout. A worker waits on a semaphore, checks,
 * and posts back through a uv_async; a repeat timer on the caller's loop posts the semaphore.
 * The last reported tag is remembered, so an unchanged tag is not announced again. */
#define EDC_UPDATE_POLL_INTERVAL_MS (10 * 60 * 1000)

/* Called on the loop thread, only when a newer release exists with a tag not yet reported --
 * never on a failed check, where there is nothing the user could do. */
typedef void (*edc_update_found_fn)(const char *tag, const char *asset, void *ud);

/* |loop| is the caller's (the result is posted there). |delay_ms| is load-bearing: the launch
 * path is busy with the model request then, and a competing check would delay the first thing
 * the user sees. |interval_ms| is the wait between later rounds; 0 makes it a one-shot check.
 * Both are parameterised so a test can drive several rounds in milliseconds.
 *
 * NULL when nothing was started -- no check configured, no CA bundle, or no thread. Each of
 * those is "carry on without checking", never an error. The loop must outlive the service. */
struct edc_update_service *edc_update_service_start(uv_loop_t *loop, const char *cacert_path, const char *api_url,
                                                    const char *current_version, bool allow_pre, uint64_t delay_ms,
                                                    uint64_t interval_ms, edc_update_found_fn on_found, void *ud);

/* Join the worker and free. Safe with NULL, and safe from the loop thread (the worker never
 * touches the loop synchronously). Must be called before the loop is destroyed. */
void edc_update_service_stop(struct edc_update_service *svc);

#endif
