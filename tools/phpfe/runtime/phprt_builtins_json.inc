/* json_encode / json_decode (ext/json's output and errors) and the error and exception handlers. */
#include <ctype.h>

static int json_error; /* json_last_error() */

enum { JSON_HEX_TAG = 1, JSON_HEX_AMP = 2, JSON_HEX_APOS = 4, JSON_HEX_QUOT = 8, JSON_FORCE_OBJECT = 16,
       JSON_NUMERIC_CHECK = 32, JSON_UNESCAPED_SLASHES = 64, JSON_PRETTY_PRINT = 128, JSON_UNESCAPED_UNICODE = 256,
       JSON_PARTIAL_OUTPUT_ON_ERROR = 512, JSON_PRESERVE_ZERO_FRACTION = 1024, JSON_UNESCAPED_LINE_TERMINATORS = 2048,
       JSON_OBJECT_AS_ARRAY = 1, JSON_BIGINT_AS_STRING = 2, JSON_INVALID_UTF8_IGNORE = 1048576,
       JSON_INVALID_UTF8_SUBSTITUTE = 2097152, JSON_THROW_ON_ERROR = 4194304 };

static const char *json_msg(int e) {
  static const char *m[] = {"No error", "Maximum stack depth exceeded", "State mismatch (invalid or malformed JSON)",
                            "Control character error, possibly incorrectly encoded", "Syntax error",
                            "Malformed UTF-8 characters, possibly incorrectly encoded", "Recursion detected",
                            "Inf and NaN cannot be JSON encoded", "Type is not supported",
                            "The decoded property name is invalid", "Single unpaired UTF-16 surrogate in unicode escape",
                            "Non-backed enums have no value"};
  return e >= 0 && e <= 11 ? m[e] : "Unknown error";
}

/* The code point of the UTF-8 sequence at S (length *N), or -1 when it is malformed. */
static int32_t utf8_decode(const unsigned char *s, int64_t len, int *n) {
  unsigned c = s[0];
  if (c < 0x80) {
    *n = 1;
    return (int32_t)c;
  }
  int k = c >= 0xf0 && c < 0xf5 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 && c < 0xe0 ? 2 : 0;
  if (!k || len < k) return -1;
  int32_t cp = (int32_t)(c & (0x7f >> k));
  for (int i = 1; i < k; i++) {
    if ((s[i] & 0xc0) != 0x80) return -1;
    cp = (cp << 6) | (s[i] & 0x3f);
  }
  if ((k == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) || (k == 4 && (cp < 0x10000 || cp > 0x10ffff)))
    return -1;
  *n = k;
  return cp;
}

static void utf8_put(Buf *b, int32_t cp) {
  char t[4];
  int n;
  if (cp < 0x80) { t[0] = (char)cp; n = 1; }
  else if (cp < 0x800) { t[0] = (char)(0xc0 | (cp >> 6)); t[1] = (char)(0x80 | (cp & 0x3f)); n = 2; }
  else if (cp < 0x10000) { t[0] = (char)(0xe0 | (cp >> 12)); t[1] = (char)(0x80 | ((cp >> 6) & 0x3f)); t[2] = (char)(0x80 | (cp & 0x3f)); n = 3; }
  else { t[0] = (char)(0xf0 | (cp >> 18)); t[1] = (char)(0x80 | ((cp >> 12) & 0x3f)); t[2] = (char)(0x80 | ((cp >> 6) & 0x3f)); t[3] = (char)(0x80 | (cp & 0x3f)); n = 4; }
  buf_put(b, t, n);
}

static int json_str(Buf *b, const char *s, int64_t len, int64_t flags) {
  char tmp[16];
  if (flags & JSON_NUMERIC_CHECK) {
    int64_t l;
    double dv;
    int k = numeric_str(s, len, &l, &dv, NULL);
    if (k == 2) {
      snprintf(tmp, sizeof tmp, "%lld", (long long)l);
      buf_puts(b, tmp);
      return 1;
    }
    if (k == 1) {
      char d[64];
      fmt_double(dv, 17, 1, d);
      buf_puts(b, d);
      return 1;
    }
  }
  buf_puts(b, "\"");
  for (int64_t i = 0; i < len;) {
    unsigned char c = (unsigned char)s[i];
    if (c >= 0x80) {
      int n;
      int32_t cp = utf8_decode((const unsigned char *)s + i, len - i, &n);
      if (cp < 0) {
        if (flags & JSON_INVALID_UTF8_IGNORE) { i++; continue; }
        if (flags & JSON_INVALID_UTF8_SUBSTITUTE) {
          if (flags & JSON_UNESCAPED_UNICODE) buf_puts(b, "\xef\xbf\xbd");
          else buf_puts(b, "\\ufffd");
          i++;
          continue;
        }
        json_error = 5;
        return 0;
      }
      if ((flags & JSON_UNESCAPED_UNICODE) && !((cp == 0x2028 || cp == 0x2029) && !(flags & JSON_UNESCAPED_LINE_TERMINATORS))) {
        buf_put(b, s + i, n);
      } else if (cp >= 0x10000) {
        cp -= 0x10000;
        snprintf(tmp, sizeof tmp, "\\u%04x\\u%04x", 0xd800 | (cp >> 10), 0xdc00 | (cp & 0x3ff));
        buf_puts(b, tmp);
      } else {
        snprintf(tmp, sizeof tmp, "\\u%04x", cp);
        buf_puts(b, tmp);
      }
      i += n;
      continue;
    }
    switch (c) {
      case '"': buf_puts(b, (flags & JSON_HEX_QUOT) ? "\\u0022" : "\\\""); break;
      case '\\': buf_puts(b, "\\\\"); break;
      case '/': buf_puts(b, (flags & JSON_UNESCAPED_SLASHES) ? "/" : "\\/"); break;
      case '\b': buf_puts(b, "\\b"); break;
      case '\f': buf_puts(b, "\\f"); break;
      case '\n': buf_puts(b, "\\n"); break;
      case '\r': buf_puts(b, "\\r"); break;
      case '\t': buf_puts(b, "\\t"); break;
      case '<': buf_puts(b, (flags & JSON_HEX_TAG) ? "\\u003C" : "<"); break;
      case '>': buf_puts(b, (flags & JSON_HEX_TAG) ? "\\u003E" : ">"); break;
      case '&': buf_puts(b, (flags & JSON_HEX_AMP) ? "\\u0026" : "&"); break;
      case '\'': buf_puts(b, (flags & JSON_HEX_APOS) ? "\\u0027" : "'"); break;
      default:
        if (c < 0x20) {
          snprintf(tmp, sizeof tmp, "\\u%04x", c);
          buf_puts(b, tmp);
        } else {
          buf_put(b, (const char *)&c, 1);
        }
    }
    i++;
  }
  buf_puts(b, "\"");
  return 1;
}

static void json_nl(Buf *b, int64_t flags, int depth) {
  if (!(flags & JSON_PRETTY_PRINT)) return;
  buf_puts(b, "\n");
  for (int i = 0; i < depth; i++) buf_puts(b, "    ");
}

static int json_value(Buf *b, const PV *v0, int64_t flags, int depth);

/* An array as a list or an object; KEYS NULL: an object's visible properties already collected in A. */
static int json_container(Buf *b, PArr *a, int64_t flags, int depth, int as_object) {
  int64_t count = 0;
  int ok = 1;
  for (int64_t e = 0; e < a->n; e++)
    if (a->vals[e].tag != PHP_UNDEF) count++;
  if (!as_object) {
    /* a list: keys 0..n-1 in order */
    int64_t i = 0;
    for (int64_t e = 0; e < a->n && !as_object; e++) {
      if (a->vals[e].tag == PHP_UNDEF) continue;
      if (a->keys[e].tag != PHP_LONG || a->keys[e].v != i++) as_object = 1;
    }
  }
  if (flags & JSON_FORCE_OBJECT) as_object = 1;
  if (depth >= 512) {
    json_error = 1;
    return 0;
  }
  buf_puts(b, as_object ? "{" : "[");
  int first = 1;
  for (int64_t e = 0; e < a->n; e++) {
    if (a->vals[e].tag == PHP_UNDEF) continue;
    if (!first) buf_puts(b, ",");
    first = 0;
    json_nl(b, flags, depth + 1);
    if (as_object) {
      if (a->keys[e].tag == PHP_LONG) {
        char t[32];
        snprintf(t, sizeof t, "\"%lld\"", (long long)a->keys[e].v);
        buf_puts(b, t);
      } else if (!json_str(b, str(&a->keys[e])->s, str(&a->keys[e])->len, flags & ~JSON_NUMERIC_CHECK)) {
        return 0;
      }
      buf_puts(b, (flags & JSON_PRETTY_PRINT) ? ": " : ":");
    }
    if (!json_value(b, &a->vals[e], flags, depth + 1)) {
      if (!(flags & JSON_PARTIAL_OUTPUT_ON_ERROR)) return 0;
      ok = 0;  /* the value was written as its substitute (0 or null): go on */
    }
  }
  if (count) json_nl(b, flags, depth);
  buf_puts(b, as_object ? "}" : "]");
  return ok;
}

static int json_value(Buf *b, const PV *v0, int64_t flags, int depth) {
  const PV *v = deref(v0);
  char t[64];
  switch (v->tag) {
    case PHP_NULL: case PHP_UNDEF: buf_puts(b, "null"); return 1;
    case PHP_TRUE: buf_puts(b, "true"); return 1;
    case PHP_FALSE: buf_puts(b, "false"); return 1;
    case PHP_LONG: snprintf(t, sizeof t, "%lld", (long long)v->v); buf_puts(b, t); return 1;
    case PHP_DOUBLE: {
      double d = dbl(v);
      if (isnan(d) || isinf(d)) {
        json_error = 7;
        buf_puts(b, "0");
        return 0;
      }
      fmt_double(d, 17, 1, t);
      for (char *e = t; *e; e++)
        if (*e == 'E') *e = 'e';  /* smart_str_append_double: json's exponent is lowercase */
      buf_puts(b, t);
      if ((flags & JSON_PRESERVE_ZERO_FRACTION) && !strpbrk(t, ".eE")) buf_puts(b, ".0");
      return 1;
    }
    case PHP_STRING: return json_str(b, str(v)->s, str(v)->len, flags);
    case PHP_ARRAY: return json_container(b, arr(v), flags, depth, 0);
    case PHP_OBJECT: {
      PObj *o = obj(v);
      if (instance_of_class(o->cls, find_class("JsonSerializable", 16))) {
        PCall c;
        PV r = {0};
        memset(&r, 0, sizeof r);
        phprt_resolve_method(&c, v, "jsonSerialize", NULL);
        phprt_call(&c, &r, NULL, 0);
        return json_value(b, &r, flags, depth);
      }
      if (o->cls->flags & PHPCLASS_ENUM) {
        int64_t e = arr_find_cstr(o->props, "value");
        if (e < 0) {
          json_error = 11;
          return 0;
        }
        return json_value(b, &o->props->vals[e], flags, depth);
      }
      PArr *props = obj_props_array(o, NULL, 0);
      return json_container(b, props, flags, depth, 1);
    }
    default: json_error = 8; return 0;
  }
}

/* ---- decoding */

typedef struct JP {
  const char *s, *end;
  int assoc, depth, maxdepth;
  int64_t flags;
} JP;

static void jp_ws(JP *p) {
  while (p->s < p->end && (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r')) p->s++;
}

static int jp_value(JP *p, PV *out);

static int jp_hex4(JP *p, int32_t *v) {
  if (p->end - p->s < 4) return 0;
  *v = 0;
  for (int i = 0; i < 4; i++) {
    char c = p->s[i];
    int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return 0;
    *v = *v * 16 + d;
  }
  p->s += 4;
  return 1;
}

static int jp_string(JP *p, PStr **out) {
  Buf b = {0};
  p->s++; /* " */
  while (p->s < p->end && *p->s != '"') {
    unsigned char c = (unsigned char)*p->s;
    if (c < 0x20) {
      json_error = 3;
      return 0;
    }
    if (c == '\\') {
      p->s++;
      if (p->s >= p->end) break;
      char e = *p->s++;
      switch (e) {
        case '"': buf_puts(&b, "\""); break;
        case '\\': buf_puts(&b, "\\"); break;
        case '/': buf_puts(&b, "/"); break;
        case 'b': buf_puts(&b, "\b"); break;
        case 'f': buf_puts(&b, "\f"); break;
        case 'n': buf_puts(&b, "\n"); break;
        case 'r': buf_puts(&b, "\r"); break;
        case 't': buf_puts(&b, "\t"); break;
        case 'u': {
          int32_t cp;
          if (!jp_hex4(p, &cp)) {
            json_error = 4;
            return 0;
          }
          if (cp >= 0xd800 && cp <= 0xdbff) {
            int32_t lo;
            if (p->end - p->s >= 6 && p->s[0] == '\\' && p->s[1] == 'u') {
              p->s += 2;
              if (!jp_hex4(p, &lo) || lo < 0xdc00 || lo > 0xdfff) {
                json_error = 10;
                return 0;
              }
              cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
            } else {
              json_error = 10;
              return 0;
            }
          } else if (cp >= 0xdc00 && cp <= 0xdfff) {
            json_error = 10;
            return 0;
          }
          utf8_put(&b, cp);
          break;
        }
        default: json_error = 4; return 0;
      }
      continue;
    }
    if (c >= 0x80) {
      int n;
      if (utf8_decode((const unsigned char *)p->s, p->end - p->s, &n) < 0) {
        if (p->flags & JSON_INVALID_UTF8_IGNORE) { p->s++; continue; }
        if (p->flags & JSON_INVALID_UTF8_SUBSTITUTE) { buf_puts(&b, "\xef\xbf\xbd"); p->s++; continue; }
        json_error = 5;
        return 0;
      }
      buf_put(&b, p->s, n);
      p->s += n;
      continue;
    }
    buf_put(&b, p->s, 1);
    p->s++;
  }
  if (p->s >= p->end) {
    json_error = 4;
    return 0;
  }
  p->s++;
  *out = buf_str(&b);
  return 1;
}

static int jp_value(JP *p, PV *out) {
  jp_ws(p);
  if (p->s >= p->end) {
    json_error = 4;
    return 0;
  }
  char c = *p->s;
  if (c == '{' || c == '[') {
    if (++p->depth > p->maxdepth) {
      json_error = 1;
      return 0;
    }
    int obj_ = c == '{';
    p->s++;
    PArr *a = new_arr(4);
    jp_ws(p);
    if (p->s < p->end && *p->s == (obj_ ? '}' : ']')) {
      p->s++;
    } else {
      for (;;) {
        jp_ws(p);
        PV key = {0}, val = {0};
        if (obj_) {
          if (p->s >= p->end || *p->s != '"') {
            json_error = 4;
            return 0;
          }
          PStr *k;
          if (!jp_string(p, &k)) return 0;
          set_pstr(&key, k);
          jp_ws(p);
          if (p->s >= p->end || *p->s != ':') {
            json_error = 4;
            return 0;
          }
          p->s++;
        }
        if (!jp_value(p, &val)) return 0;
        if (obj_) {
          if (!p->assoc && str(&key)->len > 0 && str(&key)->s[0] == 0) {
            json_error = 9;
            return 0;
          }
          /* an object's keys stay strings; an array's are normalized ("1" is 1) */
          PV *slot = p->assoc ? arr_lookup_w(a, &key) : NULL;
          if (!slot) {
            int64_t e = arr_find(a, &key);
            if (e >= 0) slot = &a->vals[e];
            else {
              if (a->n == a->cap) slot = arr_lookup_w(a, &key); /* grows */
              else slot = arr_lookup_w(a, &key);
            }
          }
          *slot = val;
        } else {
          *arr_append(a) = val;
        }
        jp_ws(p);
        if (p->s < p->end && *p->s == ',') {
          p->s++;
          continue;
        }
        if (p->s < p->end && *p->s == (obj_ ? '}' : ']')) {
          p->s++;
          break;
        }
        json_error = 4;
        return 0;
      }
    }
    p->depth--;
    if (obj_ && !p->assoc) {
      PObj *o = new_obj(find_class("stdClass", 8));
      for (int64_t e = 0; e < a->n; e++) {
        PV k = a->keys[e];
        if (k.tag == PHP_LONG) set_pstr(&k, to_str(&a->keys[e]));
        *arr_set_cstr(o->props, str(&k)->s) = a->vals[e];
      }
      set_pobj(out, o);
    } else {
      set_parr(out, a);
    }
    return 1;
  }
  if (c == '"') {
    PStr *s;
    if (!jp_string(p, &s)) return 0;
    set_pstr(out, s);
    return 1;
  }
  if (c == '-' || (c >= '0' && c <= '9')) {
    const char *st = p->s;
    if (*p->s == '-') p->s++;
    if (p->s >= p->end || !isdigit((unsigned char)*p->s)) {
      json_error = 4;
      return 0;
    }
    if (*p->s == '0' && p->s + 1 < p->end && isdigit((unsigned char)p->s[1])) {
      json_error = 4;
      return 0;
    }
    while (p->s < p->end && isdigit((unsigned char)*p->s)) p->s++;
    int isdbl = 0;
    if (p->s < p->end && *p->s == '.') {
      isdbl = 1;
      p->s++;
      if (p->s >= p->end || !isdigit((unsigned char)*p->s)) {
        json_error = 4;
        return 0;
      }
      while (p->s < p->end && isdigit((unsigned char)*p->s)) p->s++;
    }
    if (p->s < p->end && (*p->s == 'e' || *p->s == 'E')) {
      isdbl = 1;
      p->s++;
      if (p->s < p->end && (*p->s == '+' || *p->s == '-')) p->s++;
      if (p->s >= p->end || !isdigit((unsigned char)*p->s)) {
        json_error = 4;
        return 0;
      }
      while (p->s < p->end && isdigit((unsigned char)*p->s)) p->s++;
    }
    char *t = xalloc((size_t)(p->s - st) + 1);
    memcpy(t, st, (size_t)(p->s - st));
    t[p->s - st] = 0;
    if (!isdbl) {
      errno = 0;
      long long v = strtoll(t, NULL, 10);
      if (errno == ERANGE) {
        if (p->flags & JSON_BIGINT_AS_STRING) set_pstr(out, cstr(t));
        else set_double(out, strtod(t, NULL));
      } else {
        set_long(out, v);
      }
    } else {
      set_double(out, strtod(t, NULL));
    }
    return 1;
  }
  if (p->end - p->s >= 4 && !strncmp(p->s, "true", 4)) { p->s += 4; set_bool(out, 1); return 1; }
  if (p->end - p->s >= 5 && !strncmp(p->s, "false", 5)) { p->s += 5; set_bool(out, 0); return 1; }
  if (p->end - p->s >= 4 && !strncmp(p->s, "null", 4)) { p->s += 4; set_null(out); return 1; }
  json_error = 4;
  return 0;
}

static void json_fail(PV *r, int64_t flags) {
  if (flags & JSON_THROW_ON_ERROR) {
    int code = json_error;
    json_error = 0;
    PObj *o = new_obj(find_class("JsonException", 13));
    set_pstr(arr_set_cstr(o->props, "message"), cstr(json_msg(code)));
    set_long(arr_set_cstr(o->props, "code"), code);
    PV v = {0};
    set_pobj(&v, o);
    phprt_throw(&v);
  }
  (void)r;
}

/* ---- the error and exception handlers */

static PV error_handler, exception_handler;
static int error_handler_levels = 32767;
static PV error_handlers_saved[64], exception_handlers_saved[64];
static int nerror_saved, nexception_saved;
static int in_error_handler;

/* An error of LEVEL with message MSG: the user's handler (set_error_handler) when it takes LEVEL, else 1 to print it. */
int phprt_user_error(int level, const char *msg) {
  if (in_error_handler || error_handler.tag == PHP_UNDEF || error_handler.tag == PHP_NULL ||
      !(error_handler_levels & level)) {
    phprt_note_error(level, msg);
    return 1;
  }
  PCall c;
  phprt_resolve_callable(&c, &error_handler);
  PV args[4], r;
  set_long(&args[0], level);
  set_pstr(&args[1], cstr(msg));
  set_pstr(&args[2], cstr(phprt_file ? phprt_file : ""));
  set_long(&args[3], phprt_line);
  memset(&r, 0, sizeof r);
  in_error_handler = 1;
  int line = phprt_line;
  const char *file = phprt_file;
  /* an exception thrown by the handler leaves through here: the flag must not stay set */
  void *jb = phprt_try_push();
  if (_setjmp(jb) == 0) {
    phprt_call(&c, &r, args, 4);
    phprt_try_pop();
  } else {
    in_error_handler = 0;
    phprt_file = file;
    phprt_line = line;
    PV e = {0};
    memset(&e, 0, sizeof e);
    phprt_exc_take(&e);
    phprt_throw(&e);
  }
  in_error_handler = 0;
  phprt_file = file;
  phprt_line = line;
  if (deref(&r)->tag != PHP_FALSE) return 0;
  phprt_note_error(level, msg);
  return 1;
}

/* An uncaught exception: the set_exception_handler handler, if any (1 when it ran). */
int phprt_user_exception(PObj *o) {
  if (exception_handler.tag == PHP_UNDEF || exception_handler.tag == PHP_NULL) return 0;
  PV h = exception_handler;
  set_null(&exception_handler);
  PCall c;
  phprt_resolve_callable(&c, &h);
  PV arg = {0}, r = {0};
  set_pobj(&arg, o);
  memset(&r, 0, sizeof r);
  phprt_call(&c, &r, &arg, 1);
  return 1;
}

static int json_builtin(int id, PV *r, PV *args, int nargs) {
  switch (id) {
    case B_JSON_ENCODE: {
      int64_t flags = nargs > 1 ? get_long(deref(&args[1])) : 0;
      json_error = 0;
      Buf b = {0};
      int ok = json_value(&b, &args[0], flags, 0);
      if (!ok && !(flags & JSON_PARTIAL_OUTPUT_ON_ERROR)) {
        free(b.p);
        json_fail(r, flags);
        set_bool(r, 0);
        return 1;
      }
      if (flags & JSON_THROW_ON_ERROR) json_error = 0;
      set_pstr(r, buf_str(&b));
      return 1;
    }
    case B_JSON_DECODE: {
      PStr *s = to_str(deref(&args[0]));
      int64_t flags = nargs > 3 ? get_long(deref(&args[3])) : 0;
      int assoc = nargs > 1 && deref(&args[1])->tag != PHP_NULL ? phprt_truthy(&args[1]) : (flags & JSON_OBJECT_AS_ARRAY) != 0;
      int64_t depth = nargs > 2 ? get_long(deref(&args[2])) : 512;
      json_error = 0;
      if (s->len == 0) {
        json_error = 4;
        json_fail(r, flags);
        set_null(r);
        return 1;
      }
      JP p = {s->s, s->s + s->len, assoc, 0, (int)depth, flags};
      PV v = {0};
      memset(&v, 0, sizeof v);
      if (jp_value(&p, &v)) {
        jp_ws(&p);
        if (p.s != p.end) json_error = 4;
      }
      if (json_error) {
        json_fail(r, flags);
        set_null(r);
        return 1;
      }
      *r = v;
      return 1;
    }
    case B_JSON_LAST_ERROR: set_long(r, json_error); return 1;
    case B_JSON_LAST_ERROR_MSG: set_pstr(r, cstr(json_msg(json_error))); return 1;
    case B_SET_ERROR_HANDLER: {
      if (error_handler.tag == PHP_UNDEF) set_null(&error_handler);
      *r = pv_copy(&error_handler);
      if (nerror_saved < 64) error_handlers_saved[nerror_saved++] = pv_copy(&error_handler);
      error_handler = pv_copy(deref(&args[0]));
      error_handler_levels = nargs > 1 ? (int)get_long(deref(&args[1])) : 32767;
      return 1;
    }
    case B_RESTORE_ERROR_HANDLER:
      if (nerror_saved > 0) {
        error_handler = error_handlers_saved[--nerror_saved];
      } else {
        set_null(&error_handler);
      }
      set_bool(r, 1);
      return 1;
    case B_SET_EXCEPTION_HANDLER: {
      if (exception_handler.tag == PHP_UNDEF) set_null(&exception_handler);
      *r = pv_copy(&exception_handler);
      if (nexception_saved < 64) exception_handlers_saved[nexception_saved++] = pv_copy(&exception_handler);
      exception_handler = pv_copy(deref(&args[0]));
      return 1;
    }
    case B_RESTORE_EXCEPTION_HANDLER:
      if (nexception_saved > 0) {
        exception_handler = exception_handlers_saved[--nexception_saved];
      } else {
        set_null(&exception_handler);
      }
      set_bool(r, 1);
      return 1;
    case B_TRIGGER_ERROR:
    case B_USER_ERROR: {
      PStr *m = to_str(deref(&args[0]));
      int level = nargs > 1 ? (int)get_long(deref(&args[1])) : 1024;
      if (level != 256 && level != 512 && level != 1024 && level != 16384)
        fatalf("ValueError", "%s(): Argument #2 ($error_level) must be one of E_USER_ERROR, E_USER_WARNING, E_USER_NOTICE, or E_USER_DEPRECATED",
               id == B_TRIGGER_ERROR ? "trigger_error" : "user_error");
      if (phprt_user_error(level, m->s)) {
        if (!phprt_silence) {
          fflush(stdout);
          const char *kind = level == 256 ? "Fatal error" : level == 512 ? "Warning" : level == 1024 ? "Notice" : "Deprecated";
          fprintf(stderr, "PHP %s:  %s in %s on line %d\n", kind, m->s, phprt_file ? phprt_file : "", phprt_line);
        }
        if (level == 256) exit(255);
      }
      set_bool(r, 1);
      return 1;
    }
    default: return 0;
  }
}
