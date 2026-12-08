/* HTTP(S) easy handles using libcurl. Callback exceptions are rethrown after libcurl returns. */
#include <curl/curl.h>

typedef struct {
  CURL *easy;
  struct curl_slist *headers;
  int return_transfer;
  int active;
  PV header_callback, write_callback;
  CURLcode error;
  char error_text[CURL_ERROR_SIZE];
} PHPCurl;

typedef struct {
  PHPCurl *curl;
  PV handle, exception;
  Buf body;
} PHPCurlTransfer;

static size_t php_curl_invoke(PHPCurlTransfer *transfer, const PV *callback, char *data, size_t n) {
  if (transfer->exception.tag != PHP_UNDEF) return 0;
  if (setjmp(*(jmp_buf *)phprt_try_push()) != 0) {
    phprt_exc_take(&transfer->exception);
    return 0;
  }
  if (callback->tag == PHP_NULL)
    fatalf("Error", "Invalid callback , no array or string given");
  PCall call;
  phprt_resolve_callable(&call, callback);
  PV args[2] = {transfer->handle, {0}}, result = {0};
  set_pstr(&args[1], new_str(data, n));
  phprt_call(&call, &result, args, 2);
  size_t consumed = (size_t)get_long(&result);
  phprt_try_pop();
  return consumed;
}

static size_t php_curl_write(char *data, size_t size, size_t count, void *opaque) {
  PHPCurlTransfer *transfer = opaque;
  size_t n = size * count;
  if (transfer->curl->write_callback.tag != PHP_UNDEF)
    return php_curl_invoke(transfer, &transfer->curl->write_callback, data, n);
  buf_put(&transfer->body, data, n);
  return n;
}

static size_t php_curl_header(char *data, size_t size, size_t count, void *opaque) {
  PHPCurlTransfer *transfer = opaque;
  return php_curl_invoke(transfer, &transfer->curl->header_callback, data, size * count);
}

static void php_curl_defaults(PHPCurl *c) {
  curl_easy_setopt(c->easy, CURLOPT_ERRORBUFFER, c->error_text);
  curl_easy_setopt(c->easy, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c->easy, CURLOPT_PROTOCOLS_STR, "http,https");
  curl_easy_setopt(c->easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
}

static CURLcode php_curl_option(PHPCurl *c, int64_t option, const PV *value) {
  switch (option) {
    case 19913: /* CURLOPT_RETURNTRANSFER is specific to PHP. */
      c->return_transfer = phprt_truthy(value);
      c->write_callback = (PV){0};
      return CURLE_OK;
    case CURLOPT_HEADERFUNCTION:
      c->header_callback = pv_copy(value);
      return CURLE_OK;
    case CURLOPT_WRITEFUNCTION:
      c->write_callback = pv_copy(value);
      c->return_transfer = 0;
      return CURLE_OK;
    case CURLOPT_URL:
    case CURLOPT_CUSTOMREQUEST:
    case CURLOPT_USERAGENT:
    case CURLOPT_REFERER:
    case CURLOPT_ACCEPT_ENCODING:
    case CURLOPT_CAINFO:
    case CURLOPT_CAPATH:
    case CURLOPT_COOKIE:
    case CURLOPT_PROXY: {
      PStr *s = to_str(value);
      if (memchr(s->s, 0, s->len))
        fatalf("ValueError", "curl_setopt(): Argument #3 ($value) must not contain any null bytes");
      return curl_easy_setopt(c->easy, (CURLoption)option, s->s);
    }
    case CURLOPT_TIMEOUT:
    case CURLOPT_CONNECTTIMEOUT:
    case CURLOPT_TIMEOUT_MS:
    case CURLOPT_CONNECTTIMEOUT_MS:
    case CURLOPT_MAXREDIRS:
    case CURLOPT_SSL_VERIFYHOST:
    case CURLOPT_HTTP_VERSION:
      return curl_easy_setopt(c->easy, (CURLoption)option, (long)get_long(value));
    case CURLOPT_POST:
    case CURLOPT_HTTPGET:
    case CURLOPT_HEADER:
    case CURLOPT_NOBODY:
    case CURLOPT_FOLLOWLOCATION:
    case CURLOPT_FAILONERROR:
    case CURLOPT_SSL_VERIFYPEER:
    case CURLOPT_VERBOSE:
      return curl_easy_setopt(c->easy, (CURLoption)option, (long)phprt_truthy(value));
    case CURLOPT_POSTFIELDS: {
      if (value->tag == PHP_ARRAY) break; /* Multipart form data is outside this subset. */
      PStr *s = to_str(value);
      CURLcode rc = curl_easy_setopt(c->easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)s->len);
      if (rc != CURLE_OK) return rc;
      return curl_easy_setopt(c->easy, CURLOPT_COPYPOSTFIELDS, s->s);
    }
    case CURLOPT_HTTPHEADER: {
      if (value->tag != PHP_ARRAY)
        fatalf("TypeError", "curl_setopt(): The CURLOPT_HTTPHEADER option must have an array value");
      const PArr *a = arr(value);
      struct curl_slist *headers = NULL;
      for (int64_t i = 0; i < a->n; i++) {
        if (a->vals[i].tag == PHP_UNDEF) continue;
        PStr *line = to_str(deref(&a->vals[i]));
        struct curl_slist *next = curl_slist_append(headers, line->s);
        if (!next) {
          curl_slist_free_all(headers);
          return CURLE_OUT_OF_MEMORY;
        }
        headers = next;
      }
      CURLcode rc = curl_easy_setopt(c->easy, CURLOPT_HTTPHEADER, headers);
      if (rc == CURLE_OK) {
        curl_slist_free_all(c->headers);
        c->headers = headers;
      } else curl_slist_free_all(headers);
      return rc;
    }
  }
  return CURLE_UNKNOWN_OPTION;
}

static int php_curl_info(PHPCurl *c, int64_t option, PV *out) {
  switch (option) {
    case CURLINFO_EFFECTIVE_URL:
    case CURLINFO_CONTENT_TYPE:
    case CURLINFO_REDIRECT_URL: {
      char *s = NULL;
      if (curl_easy_getinfo(c->easy, (CURLINFO)option, &s) != CURLE_OK) return 0;
      if (s) set_pstr(out, cstr(s));
      else set_null(out);
      return 1;
    }
    case CURLINFO_RESPONSE_CODE:
    case CURLINFO_HEADER_SIZE:
    case CURLINFO_REQUEST_SIZE:
    case CURLINFO_REDIRECT_COUNT:
    case CURLINFO_HTTP_VERSION: {
      long value;
      if (curl_easy_getinfo(c->easy, (CURLINFO)option, &value) != CURLE_OK) return 0;
      set_long(out, value);
      return 1;
    }
    case CURLINFO_TOTAL_TIME: {
      double value;
      if (curl_easy_getinfo(c->easy, (CURLINFO)option, &value) != CURLE_OK) return 0;
      set_double(out, value);
      return 1;
    }
  }
  return 0;
}

static int curl_builtin(PV *r, PV *args, int nargs) {
  const char *op = to_str(deref(&args[0]))->s;
  if (!strcmp(op, "init")) {
    CURL *easy = curl_easy_init();
    if (!easy) {
      set_bool(r, 0);
      return 1;
    }
    PHPCurl *c = xalloc(sizeof *c);
    *c = (PHPCurl){.easy = easy};
    php_curl_defaults(c);
    phprt_new_res(r, NULL, c)->type = "curl";
    return 1;
  }
  if (nargs < 2) fatalf("ArgumentCountError", "__phprt_curl(): Missing handle");
  const PV *handle = deref(&args[1]);
  if (handle->tag != PHP_RESOURCE || strcmp(res_of(handle)->type, "curl") || !res_of(handle)->dir)
    fatalf("Error", "CurlHandle object is not initialized");
  PRes *resource = res_of(handle);
  PHPCurl *c = resource->dir;
  if (c->active && (!strcmp(op, "release") || !strcmp(op, "close")))
    fatalf("Error", "curl_close(): Attempt to close cURL handle from a callback");
  if (!strcmp(op, "release")) {
    curl_easy_cleanup(c->easy);
    curl_slist_free_all(c->headers);
    free(c);
    resource->dir = NULL;
    set_null(r);
  } else if (!strcmp(op, "close")) {
    set_null(r);
  } else if (!strcmp(op, "reset")) {
    if (c->active) fatalf("Error", "curl_reset(): Attempt to reset cURL handle from a callback");
    CURL *easy = c->easy;
    curl_easy_reset(easy);
    curl_slist_free_all(c->headers);
    *c = (PHPCurl){.easy = easy};
    php_curl_defaults(c);
    set_null(r);
  } else if (!strcmp(op, "setopt")) {
    if (nargs < 4) fatalf("ArgumentCountError", "__phprt_curl(): Missing option or value");
    if (c->active) fatalf("Error", "curl_setopt(): Attempt to change cURL options from a callback");
    c->error = php_curl_option(c, get_long(deref(&args[2])), deref(&args[3]));
    c->error_text[0] = 0;
    set_bool(r, c->error == CURLE_OK);
  } else if (!strcmp(op, "exec")) {
    if (nargs < 3) fatalf("ArgumentCountError", "__phprt_curl(): Missing CurlHandle object");
    if (c->active) fatalf("Error", "curl_exec(): Attempt to execute cURL handle from a callback");
    PHPCurlTransfer transfer = {.curl = c, .handle = *deref(&args[2])};
    c->error_text[0] = 0;
    curl_easy_setopt(c->easy, CURLOPT_WRITEFUNCTION, php_curl_write);
    curl_easy_setopt(c->easy, CURLOPT_WRITEDATA, &transfer);
    if (c->header_callback.tag != PHP_UNDEF) {
      curl_easy_setopt(c->easy, CURLOPT_HEADERFUNCTION, php_curl_header);
      curl_easy_setopt(c->easy, CURLOPT_HEADERDATA, &transfer);
    }
    c->active = 1;
    c->error = curl_easy_perform(c->easy);
    c->active = 0;
    curl_easy_setopt(c->easy, CURLOPT_HEADERFUNCTION, NULL);
    curl_easy_setopt(c->easy, CURLOPT_HEADERDATA, NULL);
    curl_easy_setopt(c->easy, CURLOPT_WRITEFUNCTION, NULL);
    curl_easy_setopt(c->easy, CURLOPT_WRITEDATA, NULL);
    Buf body = transfer.body;
    if (transfer.exception.tag != PHP_UNDEF) {
      free(body.p);
      phprt_rethrow(&transfer.exception);
    }
    if (!c->return_transfer && body.n) phprt_out(body.p, body.n);
    if (c->error == CURLE_OK && c->return_transfer) set_pstr(r, new_str(body.p ? body.p : "", body.n));
    else set_bool(r, c->error == CURLE_OK);
    free(body.p);
  } else if (!strcmp(op, "errno")) {
    set_long(r, c->error);
  } else if (!strcmp(op, "error")) {
    const char *message = c->error_text[0] ? c->error_text : curl_easy_strerror(c->error);
    set_pstr(r, cstr(c->error == CURLE_OK ? "" : message));
  } else if (!strcmp(op, "info")) {
    int64_t option = nargs > 2 ? get_long(deref(&args[2])) : 0;
    if (option) {
      if (!php_curl_info(c, option, r) || r->tag == PHP_NULL) set_bool(r, 0);
    } else {
      static const struct { CURLINFO option; const char *key; } infos[] = {
        {CURLINFO_EFFECTIVE_URL, "url"}, {CURLINFO_CONTENT_TYPE, "content_type"},
        {CURLINFO_RESPONSE_CODE, "http_code"}, {CURLINFO_HEADER_SIZE, "header_size"},
        {CURLINFO_REQUEST_SIZE, "request_size"}, {CURLINFO_REDIRECT_COUNT, "redirect_count"},
        {CURLINFO_REDIRECT_URL, "redirect_url"}, {CURLINFO_HTTP_VERSION, "http_version"},
        {CURLINFO_TOTAL_TIME, "total_time"},
      };
      PArr *a = new_arr(sizeof(infos) / sizeof(infos[0]));
      for (size_t i = 0; i < sizeof(infos) / sizeof(infos[0]); i++) {
        PV *value = arr_set_cstr(a, infos[i].key);
        if (php_curl_info(c, infos[i].option, value) && value->tag == PHP_NULL &&
            infos[i].option == CURLINFO_REDIRECT_URL) set_pstr(value, cstr(""));
      }
      set_parr(r, a);
    }
  } else return 0;
  return 1;
}
