#include "edc_update_service.h"

#include "edc_update.h"
#include "log.h"

#include <stdlib.h>
#include <string.h>

/* One check per launch, off every thread that matters. The worker blocks for up to one timeout,
 * so it cannot be the UI thread nor the actor loop; it gets its own thread and posts the result
 * back with uv_async. The delay before the request is load-bearing, not cosmetic: a semaphore
 * makes the worker WAIT for the timer rather than merely postponing the report. */
struct edc_update_service
{
    uv_thread_t worker;
    bool worker_started;
    uv_sem_t go;
    bool sem_ready;

    uv_async_t found;
    uv_timer_t delay;
    bool found_ready;
    bool delay_ready;
    bool handles_closing;
    int closes_needed;
    int closes_done;

    sds cacert;
    sds api_url;
    sds current_version;
    bool allow_pre;

    sds found_tag;
    sds found_asset;
    bool has_result;

    edc_update_found_fn on_found;
    void *ud;
};

static void update_worker(void *arg)
{
    struct edc_update_service *svc = arg;

    uv_sem_wait(&svc->go);

    sds tag = NULL, asset = NULL;
    edc_update_diag diag;
    diag.outcome = EDC_UPDATE_UP_TO_DATE;
    diag.http_status = 0;
    const bool found = edc_update_check_ex(svc->cacert, svc->api_url, svc->current_version, svc->allow_pre,
                                           1u << 20 , 10000 , &tag, &asset, &diag);
    if (found)
    {
        svc->found_tag = tag;
        svc->found_asset = asset;
        svc->has_result = true;
        uv_async_send(&svc->found);
        return;
    }

    log_debug("update check: %s (http %d)", edc_update_outcome_name(diag.outcome), diag.http_status);
    if (tag)
        sdsfree(tag);
    if (asset)
        sdsfree(asset);
}

static void update_on_async(uv_async_t *handle)
{
    struct edc_update_service *svc = handle->data;
    if (!svc || !svc->has_result)
        return;
    svc->has_result = false;
    if (svc->on_found)
        svc->on_found(svc->found_tag, svc->found_asset, svc->ud);
}

static void update_on_delay(uv_timer_t *handle)
{
    struct edc_update_service *svc = handle->data;
    if (!svc)
        return;
    uv_timer_stop(handle);
    uv_sem_post(&svc->go);
}

/* Freed only when BOTH closes have come back: uv_close is asynchronous, so freeing the struct
 * from stop() left libuv reading a freed handle in uv__run_closing_handles -- the
 * heap-use-after-free ASan reported. The second close to arrive does the teardown. */
static void update_close_cb(uv_handle_t *handle)
{
    struct edc_update_service *svc = handle->data;
    if (!svc)
        return;

    if (++svc->closes_done < svc->closes_needed)
        return;

    sdsfree(svc->cacert);
    sdsfree(svc->api_url);
    sdsfree(svc->current_version);
    sdsfree(svc->found_tag);
    sdsfree(svc->found_asset);
    if (svc->sem_ready)
        uv_sem_destroy(&svc->go);
    free(svc);
}

void edc_update_service_stop(struct edc_update_service *svc)
{
    if (!svc)
        return;

    /* Release a worker parked on the semaphore BEFORE joining, or the join waits for a delay
     * that will never fire. Posting twice is harmless: the worker waits once. */
    if (svc->sem_ready)
        uv_sem_post(&svc->go);

    if (svc->worker_started)
        uv_thread_join(&svc->worker);

    /* Close, do not destroy: loop handles belong to libuv until the loop drains. Guarded by the
     * initialised flags, because stop() is also the failure path out of start() and closing a
     * handle that was never initialised is undefined. */
    if (!svc->handles_closing)
    {
        svc->handles_closing = true;
        int closing = 0;
        if (svc->delay_ready && !uv_is_closing((uv_handle_t *)&svc->delay))
        {
            svc->delay.data = svc;
            uv_close((uv_handle_t *)&svc->delay, update_close_cb);
            closing++;
        }
        if (svc->found_ready && !uv_is_closing((uv_handle_t *)&svc->found))
        {
            svc->found.data = svc;
            uv_close((uv_handle_t *)&svc->found, update_close_cb);
            closing++;
        }
        if (closing > 0)
        {
            svc->closes_needed = closing;
            return;
        }
    }

    sdsfree(svc->cacert);
    sdsfree(svc->api_url);
    sdsfree(svc->current_version);
    sdsfree(svc->found_tag);
    sdsfree(svc->found_asset);
    if (svc->sem_ready)
        uv_sem_destroy(&svc->go);
    free(svc);
}

struct edc_update_service *edc_update_service_start(uv_loop_t *loop, const char *cacert_path, const char *api_url,
                                                    const char *current_version, bool allow_pre, uint64_t delay_ms,
                                                    edc_update_found_fn on_found, void *ud)
{
    if (!loop || !api_url || !api_url[0] || !current_version || !on_found)
        return NULL;

    struct edc_update_service *svc = calloc(1, sizeof(*svc));
    if (!svc)
        return NULL;

    svc->cacert = cacert_path ? sdsnew(cacert_path) : NULL;
    svc->api_url = sdsnew(api_url);
    svc->current_version = sdsnew(current_version);
    svc->allow_pre = allow_pre;
    svc->on_found = on_found;
    svc->ud = ud;

    if (!svc->api_url || !svc->current_version)
    {
        edc_update_service_stop(svc);
        return NULL;
    }

    if (uv_sem_init(&svc->go, 0) != 0)
    {
        sdsfree(svc->cacert);
        sdsfree(svc->api_url);
        sdsfree(svc->current_version);
        free(svc);
        return NULL;
    }
    svc->sem_ready = true;

    if (uv_async_init(loop, &svc->found, update_on_async) != 0)
    {
        edc_update_service_stop(svc);
        return NULL;
    }
    svc->found_ready = true;
    svc->found.data = svc;

    if (uv_timer_init(loop, &svc->delay) != 0)
    {
        edc_update_service_stop(svc);
        return NULL;
    }
    svc->delay_ready = true;
    svc->delay.data = svc;

    if (uv_thread_create(&svc->worker, update_worker, svc) != 0)
    {
        log_debug("update check: cannot start the worker thread");
        edc_update_service_stop(svc);
        return NULL;
    }
    svc->worker_started = true;

    uv_timer_start(&svc->delay, update_on_delay, delay_ms, 0);
    return svc;
}
