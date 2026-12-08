/* HTTP(S) easy handles using libcurl. Callback exceptions are rethrown after libcurl returns. */
#include <curl/curl.h>

typedef struct {
  CURL *easy;
  struct curl_slist *headers;
  int return_transfer;
  int active;
  PV header_callback, write_callback, read_callback, input_stream;
  PV progress_callback, xferinfo_callback;
  CURLcode error;
  char error_text[CURL_ERROR_SIZE];
} PHPCurl;

typedef struct {
  PHPCurl *curl;
  PV handle, exception;
  Buf body;
} PHPCurlTransfer;

static void php_curl_invoke(PHPCurlTransfer *transfer, const PV *callback, PV *args, int nargs, PV *result, int numeric) {
  if (transfer->exception.tag != PHP_UNDEF) return;
  if (setjmp(*(jmp_buf *)phprt_try_push()) != 0) {
    phprt_exc_take(&transfer->exception);
    return;
  }
  if (callback->tag == PHP_NULL)
    fatalf("Error", "Invalid callback , no array or string given");
  PCall call;
  phprt_resolve_callable(&call, callback);
  phprt_call(&call, result, args, nargs);
  if (numeric) set_long(result, get_long(result));
  phprt_try_pop();
}

static size_t php_curl_response(PHPCurlTransfer *transfer, const PV *callback, const char *data, size_t n) {
  PV args[2] = {transfer->handle, {0}};
  set_pstr(&args[1], new_str(data, n));
  PV result = {0};
  php_curl_invoke(transfer, callback, args, 2, &result, 1);
  return transfer->exception.tag == PHP_UNDEF ? (size_t)result.v : 0;
}

static size_t php_curl_write(char *data, size_t size, size_t count, void *opaque) {
  PHPCurlTransfer *transfer = opaque;
  size_t n = size * count;
  if (transfer->curl->write_callback.tag != PHP_UNDEF)
    return php_curl_response(transfer, &transfer->curl->write_callback, data, n);
  buf_put(&transfer->body, data, n);
  return n;
}

static size_t php_curl_header(char *data, size_t size, size_t count, void *opaque) {
  PHPCurlTransfer *transfer = opaque;
  return php_curl_response(transfer, &transfer->curl->header_callback, data, size * count);
}

static int php_curl_input_stream(const PV *value) {
  if (value->tag != PHP_RESOURCE) return 0;
  const PRes *stream = res_of(value);
  return !stream->closed && stream->fp && !strcmp(stream->type, "stream");
}

static size_t php_curl_read(char *data, size_t size, size_t count, void *opaque) {
  PHPCurlTransfer *transfer = opaque;
  PHPCurl *c = transfer->curl;
  size_t capacity = size * count;
  int has_stream = php_curl_input_stream(&c->input_stream);
  if (c->read_callback.tag == PHP_UNDEF) {
    if (!has_stream) return 0;
    FILE *fp = res_of(&c->input_stream)->fp;
    size_t n = fread(data, 1, capacity, fp);
    return ferror(fp) ? CURL_READFUNC_ABORT : n;
  }

  PV args[3] = {transfer->handle, {0}, {0}}, result = {0};
  if (has_stream) args[1] = c->input_stream;
  else set_null(&args[1]);
  set_long(&args[2], capacity);
  php_curl_invoke(transfer, &c->read_callback, args, 3, &result, 0);
  if (transfer->exception.tag != PHP_UNDEF) return CURL_READFUNC_ABORT;
  const PV *value = deref(&result);
  if (value->tag == PHP_STRING) {
    const PStr *bytes = str(value);
    size_t n = (size_t)bytes->len;
    if (n > capacity) n = capacity;
    memcpy(data, bytes->s, n);
    return n;
  }
  if (value->tag != PHP_LONG || value->v == 0) return 0;
  if (value->v == CURL_READFUNC_PAUSE) return CURL_READFUNC_PAUSE;
  /* An integer cannot supply bytes. Abort instead of sending unwritten buffer contents. */
  return CURL_READFUNC_ABORT;
}

static int php_curl_progress(void *opaque, curl_off_t download_total, curl_off_t downloaded,
                             curl_off_t upload_total, curl_off_t uploaded) {
  PHPCurlTransfer *transfer = opaque;
  PHPCurl *c = transfer->curl;
  const PV *callback = c->xferinfo_callback.tag != PHP_UNDEF ? &c->xferinfo_callback : &c->progress_callback;
  PV args[5] = {transfer->handle};
  set_long(&args[1], download_total);
  set_long(&args[2], downloaded);
  set_long(&args[3], upload_total);
  set_long(&args[4], uploaded);
  PV result = {0};
  php_curl_invoke(transfer, callback, args, 5, &result, 1);
  return result.v != 0 || transfer->exception.tag != PHP_UNDEF;
}

static void php_curl_defaults(PHPCurl *c) {
  curl_easy_setopt(c->easy, CURLOPT_ERRORBUFFER, c->error_text);
  curl_easy_setopt(c->easy, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c->easy, CURLOPT_PROTOCOLS_STR, "http,https");
  curl_easy_setopt(c->easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
}

static void php_curl_version(PV *out) {
  const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
  if (!v) {
    set_bool(out, 0);
    return;
  }
  PArr *info = new_arr(16), *protocols = new_arr(2);
  set_long(arr_set_cstr(info, "version_number"), v->version_num);
  set_long(arr_set_cstr(info, "age"), v->age);
  set_long(arr_set_cstr(info, "features"), v->features);
  set_long(arr_set_cstr(info, "ssl_version_number"), 0);
  set_pstr(arr_set_cstr(info, "version"), cstr(v->version));
  set_pstr(arr_set_cstr(info, "host"), cstr(v->host));
  set_pstr(arr_set_cstr(info, "ssl_version"), cstr(v->ssl_version ? v->ssl_version : ""));
  set_pstr(arr_set_cstr(info, "libz_version"), cstr(v->libz_version ? v->libz_version : ""));
  for (const char *const *p = v->protocols; p && *p; p++) {
    if (!strcmp(*p, "http") || !strcmp(*p, "https")) set_pstr(arr_append(protocols), cstr(*p));
  }
  set_parr(arr_set_cstr(info, "protocols"), protocols);
  set_pstr(arr_set_cstr(info, "ares"), cstr(v->ares ? v->ares : ""));
  set_long(arr_set_cstr(info, "ares_num"), v->ares_num);
  set_pstr(arr_set_cstr(info, "libidn"), cstr(v->libidn ? v->libidn : ""));
  set_long(arr_set_cstr(info, "iconv_ver_num"), v->iconv_ver_num);
  set_pstr(arr_set_cstr(info, "libssh_version"), cstr(v->libssh_version ? v->libssh_version : ""));
  set_long(arr_set_cstr(info, "brotli_ver_num"), v->brotli_ver_num);
  set_pstr(arr_set_cstr(info, "brotli_version"), cstr(v->brotli_version ? v->brotli_version : ""));
  set_parr(out, info);
}

/* These PHP option IDs survive libcurl's deprecation of the bitmask API. */
enum { PHP_CURL_PROTOCOLS_MASK = 181, PHP_CURL_REDIR_PROTOCOLS_MASK = 182 };
/* Translate the older progress option to libcurl's current integer-counter API. */
enum { PHP_CURL_PROGRESSFUNCTION = 20056 };

/* Translate both PHP protocol option forms without broadening the HTTP(S) transport. */
static CURLcode php_curl_protocols(PHPCurl *c, int64_t option, const PV *value) {
  int64_t mask = 0;
  if (option == CURLOPT_PROTOCOLS_STR || option == CURLOPT_REDIR_PROTOCOLS_STR) {
    const PStr *list = to_str(value);
    if (memchr(list->s, 0, list->len))
      fatalf("ValueError", "curl_setopt(): Argument #3 ($value) must not contain any null bytes");
    const char *end = list->s + list->len;
    for (const char *p = list->s; p < end;) {
      const char *comma = memchr(p, ',', (size_t)(end - p));
      const char *next = comma ? comma : end;
      if (next - p == 4 && !strncasecmp(p, "http", 4)) mask |= CURLPROTO_HTTP;
      else if (next - p == 5 && !strncasecmp(p, "https", 5)) mask |= CURLPROTO_HTTPS;
      else return CURLE_UNSUPPORTED_PROTOCOL;
      if (comma && comma + 1 == end) return CURLE_UNSUPPORTED_PROTOCOL;
      p = comma ? comma + 1 : end;
    }
  } else {
    mask = get_long(value);
  }
  if (!mask || (mask & ~(int64_t)(CURLPROTO_HTTP | CURLPROTO_HTTPS))) return CURLE_UNSUPPORTED_PROTOCOL;
  const char *allowed = mask == (CURLPROTO_HTTP | CURLPROTO_HTTPS) ? "http,https"
                        : mask == CURLPROTO_HTTP ? "http" : "https";
  CURLoption target = option == CURLOPT_PROTOCOLS_STR || option == PHP_CURL_PROTOCOLS_MASK
                      ? CURLOPT_PROTOCOLS_STR : CURLOPT_REDIR_PROTOCOLS_STR;
  return curl_easy_setopt(c->easy, target, allowed);
}

static CURLcode php_curl_option(PHPCurl *c, int64_t option, const PV *value) {
  switch (option) {
    case 19913: /* CURLOPT_RETURNTRANSFER is specific to PHP. */
      c->return_transfer = phprt_truthy(value);
      c->write_callback = (PV){0};
      return CURLE_OK;
    case CURLOPT_READFUNCTION:
      c->read_callback = pv_copy(value);
      return CURLE_OK;
    case CURLOPT_READDATA:
      if (value->tag != PHP_NULL && !php_curl_input_stream(value))
        fatalf("TypeError", "curl_setopt(): supplied resource is not a valid File-Handle resource");
      c->input_stream = *value;
      return CURLE_OK;
    case CURLOPT_INFILESIZE:
      return curl_easy_setopt(c->easy, CURLOPT_INFILESIZE_LARGE, (curl_off_t)get_long(value));
    case CURLOPT_HEADERFUNCTION:
      c->header_callback = pv_copy(value);
      return CURLE_OK;
    case CURLOPT_WRITEFUNCTION:
      c->write_callback = pv_copy(value);
      c->return_transfer = 0;
      return CURLE_OK;
    case PHP_CURL_PROGRESSFUNCTION:
      c->progress_callback = pv_copy(value);
      return CURLE_OK;
    case CURLOPT_XFERINFOFUNCTION:
      c->xferinfo_callback = pv_copy(value);
      return CURLE_OK;
    case PHP_CURL_PROTOCOLS_MASK:
    case PHP_CURL_REDIR_PROTOCOLS_MASK:
    case CURLOPT_PROTOCOLS_STR:
    case CURLOPT_REDIR_PROTOCOLS_STR:
      return php_curl_protocols(c, option, value);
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
    case CURLOPT_UPLOAD:
    case CURLOPT_HTTPGET:
    case CURLOPT_HEADER:
    case CURLOPT_NOBODY:
    case CURLOPT_FOLLOWLOCATION:
    case CURLOPT_FAILONERROR:
    case CURLOPT_SSL_VERIFYPEER:
    case CURLOPT_NOSIGNAL:
    case CURLOPT_NOPROGRESS:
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
    case CURLINFO_PRIMARY_IP:
    case CURLINFO_LOCAL_IP:
    case CURLINFO_SCHEME:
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
    case CURLINFO_PRIMARY_PORT:
    case CURLINFO_LOCAL_PORT:
    case CURLINFO_HTTP_VERSION: {
      long value;
      if (curl_easy_getinfo(c->easy, (CURLINFO)option, &value) != CURLE_OK) return 0;
      set_long(out, value);
      return 1;
    }
    case CURLINFO_APPCONNECT_TIME:
    case CURLINFO_NAMELOOKUP_TIME:
    case CURLINFO_CONNECT_TIME:
    case CURLINFO_PRETRANSFER_TIME:
    case CURLINFO_STARTTRANSFER_TIME:
    case CURLINFO_REDIRECT_TIME:
    case CURLINFO_TOTAL_TIME: {
      double value;
      if (curl_easy_getinfo(c->easy, (CURLINFO)option, &value) != CURLE_OK) return 0;
      set_double(out, value);
      return 1;
    }
    case CURLINFO_SIZE_DOWNLOAD_T:
    case CURLINFO_SIZE_UPLOAD_T:
    case CURLINFO_CONTENT_LENGTH_DOWNLOAD_T:
    case CURLINFO_CONTENT_LENGTH_UPLOAD_T:
    case CURLINFO_NAMELOOKUP_TIME_T:
    case CURLINFO_CONNECT_TIME_T:
    case CURLINFO_APPCONNECT_TIME_T:
    case CURLINFO_PRETRANSFER_TIME_T:
    case CURLINFO_STARTTRANSFER_TIME_T:
    case CURLINFO_REDIRECT_TIME_T:
    case CURLINFO_TOTAL_TIME_T: {
      curl_off_t value;
      if (curl_easy_getinfo(c->easy, (CURLINFO)option, &value) != CURLE_OK) return 0;
      set_long(out, value);
      return 1;
    }
  }
  return 0;
}

static int curl_builtin(PV *r, PV *args, int nargs) {
  const char *op = to_str(deref(&args[0]))->s;
  if (!strcmp(op, "version")) {
    php_curl_version(r);
    return 1;
  }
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
    curl_easy_setopt(c->easy, CURLOPT_READFUNCTION, php_curl_read);
    curl_easy_setopt(c->easy, CURLOPT_READDATA, &transfer);
    if (c->header_callback.tag != PHP_UNDEF) {
      curl_easy_setopt(c->easy, CURLOPT_HEADERFUNCTION, php_curl_header);
      curl_easy_setopt(c->easy, CURLOPT_HEADERDATA, &transfer);
    }
    if (c->progress_callback.tag != PHP_UNDEF || c->xferinfo_callback.tag != PHP_UNDEF) {
      curl_easy_setopt(c->easy, CURLOPT_XFERINFOFUNCTION, php_curl_progress);
      curl_easy_setopt(c->easy, CURLOPT_XFERINFODATA, &transfer);
    }
    c->active = 1;
    c->error = curl_easy_perform(c->easy);
    c->active = 0;
    curl_easy_setopt(c->easy, CURLOPT_HEADERFUNCTION, NULL);
    curl_easy_setopt(c->easy, CURLOPT_HEADERDATA, NULL);
    curl_easy_setopt(c->easy, CURLOPT_WRITEFUNCTION, NULL);
    curl_easy_setopt(c->easy, CURLOPT_WRITEDATA, NULL);
    curl_easy_setopt(c->easy, CURLOPT_READFUNCTION, NULL);
    curl_easy_setopt(c->easy, CURLOPT_READDATA, NULL);
    curl_easy_setopt(c->easy, CURLOPT_XFERINFOFUNCTION, NULL);
    curl_easy_setopt(c->easy, CURLOPT_XFERINFODATA, NULL);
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
        {CURLINFO_NAMELOOKUP_TIME, "namelookup_time"}, {CURLINFO_CONNECT_TIME, "connect_time"},
        {CURLINFO_PRETRANSFER_TIME, "pretransfer_time"}, {CURLINFO_STARTTRANSFER_TIME, "starttransfer_time"},
        {CURLINFO_REDIRECT_TIME, "redirect_time"},
        {CURLINFO_PRIMARY_IP, "primary_ip"}, {CURLINFO_PRIMARY_PORT, "primary_port"},
        {CURLINFO_LOCAL_IP, "local_ip"}, {CURLINFO_LOCAL_PORT, "local_port"},
        {CURLINFO_SCHEME, "scheme"},
        {CURLINFO_NAMELOOKUP_TIME_T, "namelookup_time_us"}, {CURLINFO_CONNECT_TIME_T, "connect_time_us"},
        {CURLINFO_APPCONNECT_TIME_T, "appconnect_time_us"}, {CURLINFO_PRETRANSFER_TIME_T, "pretransfer_time_us"},
        {CURLINFO_STARTTRANSFER_TIME_T, "starttransfer_time_us"}, {CURLINFO_REDIRECT_TIME_T, "redirect_time_us"},
        {CURLINFO_TOTAL_TIME_T, "total_time_us"},
      };
      PArr *a = new_arr(sizeof(infos) / sizeof(infos[0]));
      for (size_t i = 0; i < sizeof(infos) / sizeof(infos[0]); i++) {
        PV *value = arr_set_cstr(a, infos[i].key);
        if (php_curl_info(c, infos[i].option, value) && value->tag == PHP_NULL &&
            infos[i].option != CURLINFO_CONTENT_TYPE) set_pstr(value, cstr(""));
      }
      static const struct { CURLINFO option; const char *key; } sizes[] = {
        {CURLINFO_SIZE_UPLOAD_T, "size_upload"}, {CURLINFO_SIZE_DOWNLOAD_T, "size_download"},
        {CURLINFO_CONTENT_LENGTH_UPLOAD_T, "upload_content_length"},
        {CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, "download_content_length"},
      };
      for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        PV value;
        if (php_curl_info(c, sizes[i].option, &value))
          set_double(arr_set_cstr(a, sizes[i].key), (double)value.v);
      }
      set_parr(r, a);
    }
  } else return 0;
  return 1;
}
