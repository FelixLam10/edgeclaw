#ifndef EDC_LLM_ERROR_KIND_H
#define EDC_LLM_ERROR_KIND_H

/* Tell a context overflow apart from every other failure. The provider's structured fields
 * cannot be trusted -- a real 400 came back with `type` and `code` both reading the generic
 * `invalid_request_error`, spelling the window out only in the message -- so the MESSAGE is
 * the primary key and http_status only breaks ties. The table comes from real responses.
 * A pure function: no I/O, no state, no allocation, so the whole table is testable by
 * feeding it strings. */
typedef enum
{
    EDC_LLM_ERR_OTHER = 0,          /* anything we cannot name */
    EDC_LLM_ERR_CONTEXT_OVERFLOW,   /* the request did not fit the model's window */
    EDC_LLM_ERR_RATE_LIMIT,         /* throttled -- explicitly NOT an overflow */
    EDC_LLM_ERR_AUTH,               /* missing/bad key, or not entitled to the model */
    EDC_LLM_ERR_TRANSPORT,          /* no HTTP response at all: DNS/TCP/TLS/timeout */
} edc_llm_error_kind;

edc_llm_error_kind edc_llm_error_classify(int http_status, const char *message);

const char *edc_llm_error_kind_name(edc_llm_error_kind kind);

#endif
