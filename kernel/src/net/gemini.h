#pragma once

#include <stddef.h>

void        gemini_set_endpoint(const char *url);
const char *gemini_get_endpoint(void);
void        gemini_set_api_key(const char *key);
const char *gemini_get_api_key(void);

/* Sends prompt (plus optional current C source context) over HTTP REST JSON to Gemini / Bridge.
 * Extracts text reply cleanly into reply_out. Returns HTTP code (e.g. 200) or < 0 on network error. */
int gemini_ask(const char *prompt, const char *code_ctx_opt, char *reply_out, size_t reply_cap);
