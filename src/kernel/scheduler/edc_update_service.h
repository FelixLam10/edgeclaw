#ifndef __EDC_UPDATE_SERVICE_H__
#define __EDC_UPDATE_SERVICE_H__

#include <stdbool.h>
#include <stdint.h>

#include <uv.h>

#include "sds.h"

struct edc_update_service;

/* The once-per-launch update check. NOT a scheduler service: a service re-arms on an interval
 * and this is one check per launch. Also not on the UI thread and not on the actor loop -- the
 * HTTPS client needs its own round trip, and blocking either would freeze the interface for a
 * network timeout. A worker thread runs the check and posts the result back through a uv_async
 * on the caller's loop (the same shape the device tools use for background I/O). */

/* Called on the loop thread, once, and only when a newer release exists -- never on a failed
 * check, where there is nothing the user could do. */
typedef void (*edc_update_found_fn)(const char *tag, const char *asset, void *ud);

/* |loop| is the caller's (the result is posted there). |delay_ms| is load-bearing: the launch
 * path is busy with the model request then, and a competing check would delay the first thing
 * the user sees.
 *
 * NULL when nothing was started -- no check configured, no CA bundle, or no thread. Each of
 * those is "carry on without checking", never an error. The loop must outlive the service. */
struct edc_update_service *edc_update_service_start(uv_loop_t *loop, const char *cacert_path, const char *api_url,
                                                    const char *current_version, bool allow_pre, uint64_t delay_ms,
                                                    edc_update_found_fn on_found, void *ud);

/* Join the worker and free. Safe with NULL, and safe from the loop thread (the worker never
 * touches the loop synchronously). Must be called before the loop is destroyed. */
void edc_update_service_stop(struct edc_update_service *svc);

#endif
