/* Fix-its for checks the repository's own sources seldom trigger.  Part of
   fixes.cc: included inside its anonymous namespace, after the other rules'
   helpers.  A rule writes nothing where the edit might not compile. */

/* The call of the function or method named at `i`: its `(` and `)`. */
bool call_at(const Source &s, size_t i, size_t &open, size_t &close) {
  open = i + 1;
  if (s.is(open, "<")) {
    const size_t a = s.angle(open);
    if (a == npos) return false;
    open = a + 1;
  }
  if (!s.is(open, "(") && !s.is(open, "{")) return false;
  close = s.close(open);
  return close != npos;
}

/* The first token of `a.b->c::d` ending at `last`, brackets included. */
size_t object_start(const Source &s, size_t last) {
  size_t j = last;
  for (;;) {
    if (s.is(j, ")") || s.is(j, "]") || s.is(j, ">")) {
      int depth = 0;
      size_t k = j;
      const std::string &c = s.text(j);
      const char *o = c == ")" ? "(" : c == "]" ? "[" : "<";
      for (;; --k) {
        if (s.text(k) == c) ++depth;
        else if (s.is(k, o)) --depth;
        if (depth == 0 || k == 0) break;
      }
      if (depth != 0) return npos;
      j = k;
      if (j > 0 && (s.word(j - 1) || s.is(j - 1, "]") || s.is(j - 1, ")") || s.is(j - 1, ">"))) {
        --j;
        continue;
      }
      return j;
    }
    if (j >= 2 && (s.is(j - 1, ".") || s.is(j - 1, "->") || s.is(j - 1, "::"))) {
      j -= 2;
      continue;
    }
    if (j >= 1 && s.is(j - 1, "::")) return j - 1;
    return j;
  }
}

std::string between(const Source &s, size_t open, size_t close) {
  return close > open + 1 ? s.slice(open + 1, close - 1) : std::string();
}

void replace_tokens(const Source &s, size_t from, size_t to, const std::string &with, Fixes &out) {
  out.push_back({s.begin(from), s.end(to) - s.begin(from), with});
}

/* `accept(a, b, c)` and its like become the variant that can close on exec. */
void cloexec_variant(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  size_t open, close;
  if (!s.word(i) || !call_at(s, i, open, close)) return;
  const std::string args = between(s, open, close);
  std::string with;
  if (d.check == "android-cloexec-accept" && s.is(i, "accept")) with = "accept4(" + args + ", SOCK_CLOEXEC)";
  else if (d.check == "android-cloexec-creat" && s.is(i, "creat")) {
    const auto list = elements(s, open, close);
    if (list.size() != 2) return;
    with = "open (" + s.slice(list[0].first, list[0].second) + ", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, " +
           s.slice(list[1].first, list[1].second) + ")";
  } else if (d.check == "android-cloexec-dup" && s.is(i, "dup")) with = "fcntl(" + args + ", F_DUPFD_CLOEXEC)";
  else if (d.check == "android-cloexec-epoll-create" && s.is(i, "epoll_create")) with = "epoll_create1(EPOLL_CLOEXEC)";
  else if (d.check == "android-cloexec-inotify-init" && s.is(i, "inotify_init")) with = "inotify_init1(IN_CLOEXEC)";
  else return;
  replace_tokens(s, i, close, with, out);
}

/* The finding is just past the flags argument. */
void cloexec_or(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (!s.is(i, ",") && !s.is(i, ")")) return;
  const char *flag = d.check == "android-cloexec-epoll-create1" ? " | EPOLL_CLOEXEC"
                     : d.check == "android-cloexec-memfd-create" ? " | MFD_CLOEXEC"
                     : d.check == "android-cloexec-pipe2"        ? " | O_CLOEXEC"
                     : d.check == "android-cloexec-inotify-init1" ? " | IN_CLOEXEC"
                                                                 : " | SOCK_CLOEXEC";
  out.push_back({s.begin(i), 0, flag});
}

/* Whether the nearest earlier declaration of the name at `i` has `type` for
   its tokens: the finding's type is not taken on trust where a wrong one would
   make an edit that does not compile. */
bool declared_with(const Source &s, size_t i, const std::vector<std::string> &type) {
  int closed = 0; /* blocks that ended before `i` */
  for (size_t k = i; k-- > type.size();) {
    if (s.is(k, "}")) ++closed;
    else if (s.is(k, "{") && closed > 0) --closed;
    if (closed > 0 || !s.is(k, s.text(i).c_str()) || s.is(k - 1, ".") || s.is(k - 1, "->") || s.is(k - 1, "::")) continue;
    if (!(s.is(k + 1, ";") || s.is(k + 1, "=") || s.is(k + 1, ",") || s.is(k + 1, ")") || s.is(k + 1, "{") ||
          s.is(k + 1, ":") || s.is(k + 1, "["))) {
      continue;
    }
    if (!(s.word(k - 1) || s.is(k - 1, "*") || s.is(k - 1, "&") || s.is(k - 1, ">"))) continue;
    /* A parameter of a function that ended before `i`. */
    int depth = 0;
    bool elsewhere = false;
    for (size_t j = k; j-- > 0 && !s.is(j, ";") && !s.is(j, "{") && !s.is(j, "}");) {
      if (s.is(j, ")")) ++depth;
      else if (s.is(j, "(") && depth-- == 0) {
        const size_t c = s.close(j);
        size_t body = c == npos ? s.n : c + 1;
        while (body < s.n && !s.is(body, "{") && !s.is(body, ";")) ++body;
        elsewhere = s.is(body, ";") || (s.is(body, "{") && s.close(body) < i);
        break;
      }
    }
    if (elsewhere) continue;
    for (size_t j = 0; j < type.size(); ++j) {
      if (!s.is(k - type.size() + j, type[j].c_str())) return false;
    }
    return true;
  }
  return false;
}

/* Inside a template, where one instantiation's types are not all of them. */
bool in_template(const Source &s, size_t i) {
  int braces = 0;
  for (size_t j = i; j-- > 0;) {
    if (s.is(j, "}")) {
      ++braces;
    } else if (s.is(j, "{")) {
      if (braces > 0) {
        --braces;
        continue;
      }
      for (size_t k = j; k-- > 0 && !s.is(k, ";") && !s.is(k, "{") && !s.is(k, "}");) {
        if (s.is(k, "template")) return true;
      }
    }
  }
  return false;
}

void bool_pointer(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (s.word(i) && declared_with(s, i, {"bool", "*"})) out.push_back({s.begin(i), 0, "*"});
}

/* The `{` of the class body that holds token `i`, and its `class` keyword. */
bool enclosing_class(const Source &s, size_t i, size_t &keyword, size_t &open) {
  int braces = 0;
  for (size_t j = i; j-- > 0;) {
    if (s.is(j, "}")) ++braces;
    else if (s.is(j, "{")) {
      if (braces > 0) {
        --braces;
        continue;
      }
      for (size_t k = j; k-- > 0 && !s.is(k, ";") && !s.is(k, "{") && !s.is(k, "}");) {
        if ((s.is(k, "class") || s.is(k, "struct")) && !(k > 0 && s.is(k - 1, "enum"))) {
          keyword = k;
          open = j;
          return true;
        }
      }
      return false;
    }
  }
  return false;
}

/* `D(const D &o)` passes `o` on to its one base. */
void base_copy(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t open, close, keyword, body;
  if (!s.word(i) || !call_at(s, i, open, close) || !enclosing_class(s, i, keyword, body)) return;
  if (!s.is(close - 1, "&") && !(s.word(close - 1) && !s.is(close - 2, "("))) return;
  if (!s.word(close - 1)) return;
  const std::string &param = s.text(close - 1);
  size_t colon = keyword + 2;
  if (!s.is(colon, ":")) return;
  size_t from = colon + 1;
  while (s.is(from, "public") || s.is(from, "protected") || s.is(from, "private")) ++from;
  if (!s.word(from) || !s.is(from + 1, "{")) return;
  const std::string &base = s.text(from);
  size_t after = close + 1;
  if (s.is(after, "noexcept")) after = s.is(after + 1, "(") ? s.close(after + 1) + 1 : after + 1;
  if (s.is(after, "{")) {
    out.push_back({s.begin(after), 0, " : " + base + "(" + param + ") "});
  } else if (s.is(after, ":")) {
    for (size_t j = after + 1; j < s.n && !s.is(j, "{"); ++j) {
      if (s.is(j, base.c_str()) && s.is(j + 1, "(") && s.is(j + 2, ")")) {
        out.push_back({s.begin(j + 2), 0, param});
        return;
      }
      if (s.is(j, base.c_str())) return;
      if (s.is(j + 1, "(") || s.is(j + 1, "{")) {
        j = s.close(j + 1);
        if (j == npos) return;
      }
    }
    out.push_back({s.begin(after + 1), 0, base + "(" + param + "), "});
  }
}

/* A CRTP base's public constructor becomes private, the derived class a friend. */
void crtp_constructor(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t keyword, body;
  if (!enclosing_class(s, i, keyword, body) || !s.is(keyword, "struct")) return;
  if (keyword < 2 || !s.is(keyword - 1, ">")) return;
  std::string parameter;
  for (size_t k = keyword - 1; k-- > 1;) {
    if (s.is(k - 1, "template")) {
      if (s.is(k + 1, "class") || s.is(k + 1, "typename")) parameter = s.text(k + 2);
      break;
    }
  }
  const size_t end = s.close(body);
  if (parameter.empty() || end == npos) return;
  for (size_t k = body + 1; k < end; ++k) {
    if (s.is(k, "public") || s.is(k, "private") || s.is(k, "protected") || s.is(k, "friend")) return;
  }
  size_t open, close;
  if (!call_at(s, i, open, close)) return;
  size_t last = close + 1;
  while (last < end && !s.is(last, ";") && !s.is(last, "{")) ++last;
  if (s.is(last, "{")) last = s.close(last);
  if (last == npos || last >= end) return;
  out.push_back({s.begin(s.declaration_start(i)), 0, "private:\n"});
  out.push_back({s.end(last), 0, "\npublic:\n"});
  if (s.lists.insert(body).second) out.push_back({s.begin(end), 0, "friend " + parameter + ";\n"});
}

/* `v.erase(std::remove(...))` erases to the end. */
void inaccurate_erase(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j < s.n && j < i + 8 && !s.is(j, ";"); ++j) {
    size_t open, close;
    if (!s.is(j, "erase") || !(s.is(j - 1, ".") || s.is(j - 1, "->")) || !call_at(s, j, open, close)) continue;
    if (elements(s, open, close).size() != 1) return;
    const size_t from = object_start(s, j - 2);
    if (from == npos) return;
    for (size_t k = from; k <= j - 2; ++k) {
      if (s.is(k, "(")) return; /* a call might give another container */
    }
    out.push_back({s.begin(close), 0, ", " + s.slice(from, j - 2) + s.text(j - 1) + "end()"});
    return;
  }
}

void public_shared_from_this(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j < s.n && !s.is(j, "{") && !s.is(j, ";"); ++j) {
    if (!s.is(j, "enable_shared_from_this")) continue;
    const size_t from = object_start(s, j);
    if (from == npos || from == 0) return;
    if (s.is(from - 1, "private") || s.is(from - 1, "protected")) replace_tokens(s, from - 1, from - 1, "public", out);
    else if (s.is(from - 1, ":") || s.is(from - 1, ",")) out.push_back({s.begin(from), 0, "public "});
    return;
  }
}

/* `malloc(strlen(s + 1))` is `malloc(strlen(s) + 1)`. */
void strlen_operator(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j < s.n && !s.is(j, ";"); ++j) {
    size_t open, close;
    if (!(s.is(j, "strlen") || s.is(j, "strnlen") || s.is(j, "wcslen")) || !call_at(s, j, open, close)) continue;
    if (close < open + 4 || !s.is(close - 2, "+") || !s.is(close - 1, "1")) continue;
    const bool tight = s.precedence(s.text(close + 1)) > 9 || s.precedence(s.text(j - 1)) > 9;
    const std::string call = s.text(j) + "(" + s.slice(open + 1, close - 3) + ") + 1";
    replace_tokens(s, j, close, tight ? "(" + call + ")" : call, out);
    return;
  }
}

/* `malloc(n) + 1` is `malloc(n + 1)`. */
void pointer_arithmetic_alloc(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j < s.n && !s.is(j, ";"); ++j) {
    size_t open, close;
    if (!s.word(j) || !(s.is(j, "malloc") || s.is(j, "alloca") || s.is(j, "realloc")) || !call_at(s, j, open, close)) {
      continue;
    }
    if (!s.is(close + 1, "+") && !s.is(close + 1, "-")) return;
    const size_t end = s.binary_end(close + 2, 10);
    if (end == npos) return;
    out.push_back({s.begin(close), 1, ""});
    out.push_back({s.end(end), 0, ")"});
    return;
  }
}

/* `std::move(t)` of a forwarding reference `T &&t` is `std::forward<T>(t)`. */
void forward_instead(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  while (j < s.n && j < i + 3 && !s.is(j, "move")) ++j;
  size_t open, close;
  if (!s.is(j, "move") || !call_at(s, j, open, close) || close != open + 2 || !s.word(open + 1)) return;
  const std::string &name = s.text(open + 1);
  for (size_t k = j; k-- > 2;) {
    if (s.is(k, name.c_str()) && s.is(k - 1, "&&") && s.word(k - 2)) {
      const size_t from = object_start(s, j);
      if (from != npos) replace_tokens(s, from, j, "std::forward<" + s.text(k - 2) + ">", out);
      return;
    }
  }
}

void parent_virtual_call(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.size() != 2 || !s.is(i + 1, "::")) return;
  replace_tokens(s, i, i + 1, q[1] + "::", out);
}

/* A call that returns an error number is never negative. */
void posix_compare(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (s.is(i, "<") && s.is(i + 1, "0")) replace_tokens(s, i, i, ">", out);
}

/* A name the statements from `open` to `close` declare of their own. */
bool declares(const Source &s, size_t open, size_t close) {
  for (size_t k = open + 1; k + 1 < close; ++k) {
    const bool first = s.is(k - 1, "{") || s.is(k - 1, ";") || s.is(k - 1, "}");
    if (!first || !s.word(k)) continue;
    size_t j = k + 1;
    if (s.is(j, "<") && s.angle(j) != npos) j = s.angle(j) + 1;
    while (s.is(j, "*") || s.is(j, "&") || s.is(j, "::")) ++j;
    if (s.word(j) && !s.is(k, "return") && !s.is(k, "delete")) return true;
  }
  return false;
}

/* The inner `if (b)` of an `if (b)` goes, its body stays. */
void redundant_condition(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty() || !s.is(i, "if") || !s.is(i + 1, "(")) return;
  const size_t c = s.close(i + 1);
  if (c == npos) return;
  const size_t body = c + 1;
  const bool braced = s.is(body, "{");
  const size_t end = braced ? s.close(body) : find_statement_end(s.t, body);
  if (end == npos || end + 1 >= s.n) return;
  if (c == i + 3 && s.is(i + 2, q[0].c_str())) {
    if (s.is(end + 1, "else")) return;
    const size_t first = braced ? body + 1 : body;
    out.push_back({s.begin(i), s.begin(first) - s.begin(i), ""});
    if (braced) {
      if (declares(s, body, end)) return out.clear();
      out.push_back({s.begin(end), s.begin(end + 1) - s.begin(end), ""});
    }
  } else if (s.is(i + 2, q[0].c_str()) && s.is(i + 3, "&&")) {
    for (size_t k = i + 4; k < c; ++k) {
      if (s.is(k, "||") || s.is(k, "?")) return;
    }
    out.push_back({s.begin(i + 2), s.begin(i + 4) - s.begin(i + 2), ""});
  } else if (s.is(c - 1, q[0].c_str()) && s.is(c - 2, "&&")) {
    for (size_t k = i + 2; k < c - 2; ++k) {
      if (s.is(k, "||") || s.is(k, "?")) return;
    }
    out.push_back({s.end(c - 3), s.end(c - 1) - s.end(c - 3), ""});
  }
}

/* `shared_ptr<T>(new T[n])` wants `T[]`. */
void array_pointer(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const char *name = d.check == "bugprone-shared-ptr-array-mismatch" ? "shared_ptr" : "unique_ptr";
  size_t from = i;
  while (from > 0 && !(s.is(from - 1, ";") || s.is(from - 1, "{") || s.is(from - 1, "}"))) --from;
  size_t ids = 0;
  for (size_t j = from; j < s.n && !s.is(j, ";"); ++j) ids += s.is(j, name) && s.is(j + 1, "<") ? 1 : 0;
  if (ids != 1) return;
  for (size_t j = from; j < s.n && !s.is(j, ";"); ++j) {
    if (!s.is(j, name) || !s.is(j + 1, "<")) continue;
    const size_t a = s.angle(j + 1);
    if (a == npos || !s.is(a, ">") || s.is(a - 1, "]")) return;
    /* Another declarator would take the array type too. */
    for (size_t k = a + 1; k < s.n && !s.is(k, ";"); ++k) {
      if (s.is(k, "(") || s.is(k, "{")) {
        k = s.close(k);
        if (k == npos) return;
      } else if (s.is(k, ",")) {
        return;
      }
    }
    out.push_back({s.begin(a), 0, "[]"});
    return;
  }
}

void swap_tokens(const Source &s, size_t a, size_t a_end, size_t b, size_t b_end, Fixes &out) {
  replace_tokens(s, a, a_end, s.slice(b, b_end), out);
  replace_tokens(s, b, b_end, s.slice(a, a_end), out);
}

/* The first `(` or `{` within the statement at `i` whose list has `count` elements. */
std::vector<std::pair<size_t, size_t>> arguments(const Source &s, size_t i, size_t count) {
  for (size_t j = i; j < s.n && j < i + 12 && !s.is(j, ";"); ++j) {
    if (s.is(j, "<") && s.angle(j) != npos) {
      j = s.angle(j);
    } else if (s.is(j, "(") || s.is(j, "{")) {
      const size_t c = s.close(j);
      if (c == npos) break;
      auto list = elements(s, j, c);
      if (list.size() == count) return list;
      break;
    }
  }
  return {};
}

void string_arguments(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.message.find("probably swapped") == npos) return;
  const auto list = arguments(s, i, 2);
  if (!list.empty()) swap_tokens(s, list[0].first, list[0].second, list[1].first, list[1].second, out);
}

void swapped_arguments(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  const auto list = arguments(s, i, 2);
  if (!list.empty()) swap_tokens(s, list[0].first, list[0].second, list[1].first, list[1].second, out);
}

void memset_arguments(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto list = arguments(s, i, 3);
  if (list.empty()) return;
  if (d.message.find("swapped arguments") != npos) {
    swap_tokens(s, list[1].first, list[1].second, list[2].first, list[2].second, out);
  } else if (d.message.find("'0'") != npos && s.is(list[1].first, "'0'")) {
    replace_tokens(s, list[1].first, list[1].second, "0", out);
  }
}

/* A view of a null pointer is an empty one. */
void null_view(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  auto null = [&](size_t k) { return s.is(k, "nullptr") || s.is(k, "NULL") || s.is(k, "0"); };
  while (j < s.n && j < i + 8 && !null(j) && !s.is(j, ";")) ++j;
  if (!null(j)) return;
  if (s.is(j - 1, "{") && s.is(j + 1, "}")) {
    replace_tokens(s, j, j, "", out);
  } else if (s.is(j - 1, "=") && (s.is(j + 1, ";") || s.is(j + 1, ",") || s.is(j + 1, ")"))) {
    replace_tokens(s, j, j, "{}", out);
  } else if (s.is(j - 1, "(") && s.close(j - 1) == j + 1 && s.word(j - 2) && s.word(j - 3) &&
             (s.is(j + 2, ";") || s.is(j + 2, ","))) {
    out.push_back({s.end(j - 2), s.end(j + 1) - s.end(j - 2), ""});
  }
}

void stray_semicolon(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (s.is(i, ";") && i + 1 < s.n && !s.is(i + 1, "}")) replace_tokens(s, i, i, "", out);
}

/* `std::string("x");` gets a name. */
void name_the_object(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j < s.n && !s.is(j, ";"); ++j) {
    if (s.is(j, "<") && s.angle(j) != npos) {
      j = s.angle(j);
    } else if (s.is(j, "(") || s.is(j, "{")) {
      const size_t c = s.close(j);
      if (c == npos || !s.is(c + 1, ";")) return;
      out.push_back({s.begin(j), 0, " give_me_a_name"});
      if (c == j + 1 && s.is(j, "(")) out.push_back({s.begin(j), s.end(c) - s.begin(j), ""});
      return;
    }
  }
}

/* A method meant to override takes the base's name. */
void near_miss(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.size() < 2) return;
  const std::string name = q[1].substr(q[1].rfind("::") + 2);
  while (i + 1 < s.n && !s.is(i + 1, "(")) ++i;
  if (!s.word(i)) return;
  size_t uses = 0;
  for (size_t k = 0; k < s.n; ++k) uses += s.text(k) == s.text(i) ? 1 : 0;
  if (uses == 1) replace_tokens(s, i, i, name, out);
}

/* `[=]` that only needs `this` says so. */
void capture_this(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "=") || !s.is(i - 1, "[") || !s.is(i + 1, "]")) return;
  size_t open = i + 2;
  if (s.is(open, "(")) open = s.close(open) + 1;
  while (open < s.n && !s.is(open, "{") && !s.is(open, ";")) ++open;
  const size_t close = s.is(open, "{") ? s.close(open) : npos;
  if (close == npos) return;
  /* A local of the function around it would have to be captured as well. */
  std::set<std::string> locals;
  size_t from = npos; /* the `{` of the function */
  int braces = 0;
  for (size_t k = i; k-- > 1 && from == npos;) {
    if (s.is(k, "}")) {
      ++braces;
    } else if (s.is(k, "{")) {
      if (braces > 0) --braces;
      else if (s.is(k - 1, ")") || s.is(k - 1, "const") || s.is(k - 1, "noexcept")) from = k;
    }
  }
  if (from == npos || from < 2) return;
  size_t params = from - 1;
  while (params > 0 && !s.is(params, "(")) --params;
  for (size_t k = params + 1; k < i; ++k) {
    if (s.word(k) && !s.is(k - 1, "return") && (s.word(k - 1) || s.is(k - 1, "*") || s.is(k - 1, "&") || s.is(k - 1, ">")) &&
        (s.is(k + 1, "=") || s.is(k + 1, ";") || s.is(k + 1, ",") || s.is(k + 1, ")") || s.is(k + 1, "[") ||
         s.is(k + 1, "{") || s.is(k + 1, "("))) {
      locals.insert(s.text(k));
    }
  }
  std::string captures = "this";
  for (size_t k = open + 1; k < close; ++k) {
    if (s.word(k) && !s.is(k - 1, ".") && !s.is(k - 1, "->") && !s.is(k - 1, "::") && locals.erase(s.text(k))) {
      captures += ", " + s.text(k);
    }
  }
  replace_tokens(s, i, i, captures, out);
}

void prefer_isa(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (starts(d.message, "cast<> in conditional") && s.is(i, "cast")) replace_tokens(s, i, i, "dyn_cast", out);
  else if (starts(d.message, "return value from dyn_cast<>") && s.is(i, "dyn_cast")) replace_tokens(s, i, i, "isa", out);
  else if (starts(d.message, "isa_and_nonnull<>") && s.is(i + 1, "&&")) {
    size_t name = i + 2;
    while (s.is(name + 1, "::")) name += 2;
    size_t open, close;
    if (!call_at(s, name, open, close) || !s.is(open - 1, ">")) return;
    const std::string qualifier = name > i + 2 ? s.slice(i + 2, name - 1) : std::string();
    replace_tokens(s, i, close, qualifier + "isa_and_nonnull" + s.slice(name + 1, close), out);
  }
}

/* `cast<T>(x)` where `x` is a `T` already is `x`. */
void redundant_llvm_cast(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t name = i;
  while (s.is(name + 1, "::")) name += 2;
  size_t open, close;
  if (!call_at(s, name, open, close) || close == open + 1) return;
  if (elements(s, open, close).size() != 1) return;
  const bool simple = s.unary_end(open + 1) == close - 1;
  const std::string inner = between(s, open, close);
  replace_tokens(s, i, close, simple ? inner : "(" + inner + ")", out);
}

/* `Twine t = a + b;` keeps a string. */
void twine_local(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t from = i;
  while (from > 0 && !(s.is(from - 1, ";") || s.is(from - 1, "{") || s.is(from - 1, "}"))) --from;
  size_t end = i;
  while (end < s.n && !s.is(end, ";")) {
    if (s.is(end, "(") || s.is(end, "{")) end = s.close(end);
    else ++end;
    if (end == npos) return;
  }
  size_t type = from;
  while (type < end && !s.is(type, "Twine")) ++type;
  if (!s.is(type, "Twine") || !s.word(type + 1) || !s.is(type + 2, "=") || !s.block.has("<string>")) return;
  bool sum = false;
  for (size_t k = type + 3; k < end; ++k) sum |= s.is(k, "+");
  if (!sum) return;
  replace_tokens(s, object_start(s, type), type, "std::string", out);
  out.push_back({s.begin(type + 3), 0, "("});
  out.push_back({s.end(end - 1), 0, ").str()"});
}

void static_assertion(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t open, close;
  if (!s.is(i, "assert") || !call_at(s, i, open, close)) return;
  size_t message = npos;
  for (size_t k = open + 1; k < close; ++k) {
    if (s.is(k, "&&") && s.t[k + 1].kind == EDG_TOK_STRING && k + 2 == close) message = k;
  }
  if (message == npos && edg_tidy_cxx_pre17) return;
  replace_tokens(s, i, i, "static_assert", out);
  if (message != npos) out.push_back({s.begin(message), s.begin(message + 1) - s.begin(message), ", "});
}

/* `a.reset(b.release())` is a move. */
void reset_release(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j < s.n && !s.is(j, ";"); ++j) {
    size_t open, close;
    if (!s.is(j, "reset") || !(s.is(j - 1, ".") || s.is(j - 1, "->")) || !call_at(s, j, open, close)) continue;
    if (!s.is(close - 1, ")") || !s.is(close - 2, "(") || !s.is(close - 3, "release") || (!s.is(close - 4, ".") &&
        !s.is(close - 4, "->"))) {
      return;
    }
    const size_t from = object_start(s, j - 2);
    if (from == npos) return;
    std::string to = s.slice(from, j - 2), source = s.slice(open + 1, close - 5);
    if (s.is(j - 1, "->")) to = "*" + to;
    if (s.is(close - 4, "->")) source = "*" + source;
    replace_tokens(s, from, close, to + " = std::move(" + source + ")", out);
    include(s, "<utility>", out);
    return;
  }
}

void unused_alias(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i - 1, "namespace") || !s.is(i + 1, "=")) return;
  size_t end = i + 2;
  while (end < s.n && !s.is(end, ";")) ++end;
  if (end < s.n) replace_tokens(s, i - 1, end, "", out);
}

/* `std::vector<T>(v).swap(v)` asks for what `shrink_to_fit` does. */
void shrink_to_fit(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j < s.n && !s.is(j, ";"); ++j) {
    size_t open, close;
    if (!s.is(j, "swap") || !s.is(j - 1, ".") || !call_at(s, j, open, close)) continue;
    const std::string object = between(s, open, close);
    if (object.empty() || !s.is(j - 2, ")")) return;
    const size_t from = object_start(s, i);
    if (from == npos) return;
    const std::string through = object[0] == '*' ? object.substr(1) + "->" : object + ".";
    replace_tokens(s, i, close, through + "shrink_to_fit()", out);
    return;
  }
}

/* `std::is_integral<T>::value` is `std::is_integral_v<T>`. */
void type_trait(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  if (s.is(j, "typename")) ++j;
  size_t first = j;
  while (first >= 2 && s.is(first - 1, "::")) first -= 2;
  const bool keyword = first > 0 && s.is(first - 1, "typename");
  while (s.is(j, "::") || (s.word(j) && s.is(j + 1, "::"))) j += s.is(j, "::") ? 1 : 2;
  if (!s.word(j) || !s.is(j + 1, "<")) return;
  const size_t a = s.angle(j + 1);
  if (a == npos || !s.is(a + 1, "::") || !(s.is(a + 2, "value") || s.is(a + 2, "type"))) return;
  const bool type = s.is(a + 2, "type");
  if (keyword && type) out.push_back({s.begin(first - 1), s.begin(first) - s.begin(first - 1), ""});
  out.push_back({s.end(j), 0, type ? "_t" : "_v"});
  out.push_back({s.begin(a + 1), s.end(a + 2) - s.begin(a + 1), ""});
}

/* The `>` or `>>` closing the template arguments at `i`, whatever operators
   they hold; only where `i` is known to open some. */
size_t arguments_end(const Source &s, size_t i) {
  int depth = 0;
  for (size_t j = i; j < s.n && !s.is(j, ";") && !s.is(j, "{"); ++j) {
    if (s.is(j, "(") || s.is(j, "[")) {
      j = s.close(j);
      if (j == npos) break;
    } else if (s.is(j, "<")) {
      ++depth;
    } else if (s.is(j, ">") || s.is(j, ">>")) {
      depth -= s.is(j, ">") ? 1 : 2;
      if (depth <= 0) return j;
    }
  }
  return npos;
}

/* `template <class T, enable_if_t<C, int> = 0>` and a return type of
   `enable_if<C, T>::type` as a requires clause. */
void use_requires(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  while (j < s.n && j < i + 8 && !s.is(j, "enable_if") && !s.is(j, "enable_if_t")) ++j;
  if (!(s.is(j, "enable_if") || s.is(j, "enable_if_t")) || !s.is(j + 1, "<")) return;
  const size_t a = arguments_end(s, j + 1);
  if (a == npos) return;
  /* The condition, up to the comma of its own level. */
  size_t comma = npos;
  for (size_t k = j + 2; k < a; ++k) {
    if (s.is(k, "(")) k = s.close(k);
    else if (s.is(k, "<") && arguments_end(s, k) != npos && arguments_end(s, k) < a) k = arguments_end(s, k);
    else if (s.is(k, ",")) comma = k;
    if (comma != npos || k == npos) break;
  }
  if (comma == j + 2) return;
  std::string condition = s.slice(j + 2, comma == npos ? a - 1 : comma - 1);
  /* `>>` closes the condition's arguments along with these. */
  if (comma == npos && s.is(a, ">>")) condition += ">";
  std::string result = "void";
  if (comma != npos) {
    result = s.slice(comma + 1, a - 1);
    if (s.is(a, ">>")) result += ">";
  }
  size_t type = object_start(s, j);
  if (type == npos) return;
  if (s.is(type - 1, "typename")) --type;
  size_t last = a; /* of the whole `enable_if<...>::type` */
  if (s.is(j, "enable_if")) {
    if (!s.is(a + 1, "::") || !s.is(a + 2, "type")) return;
    last = a + 2;
  }
  /* `X<T>::value` stands alone; anything else gets parentheses. */
  bool plain = condition.size() > 7 && condition.compare(condition.size() - 7, 7, "::value") == 0;
  for (const char *op : {"&&", "||", "==", "!=", "!", "+"}) plain = plain && condition.find(op) == std::string::npos;
  const std::string requirement = plain ? "requires " + condition + " " : "requires (" + condition + ") ";
  /* Where the clause goes: before the body, or the `;`. */
  auto clause = [&](size_t from) {
    size_t k = from;
    while (k < s.n && !s.is(k, "(") && !s.is(k, ";") && !s.is(k, "{")) ++k;
    const size_t c = s.is(k, "(") ? s.close(k) : npos;
    if (c == npos) return size_t(npos);
    size_t after = s.after_qualifiers(c);
    return s.is(after, "{") || s.is(after, ";") ? after : size_t(npos);
  };
  if (s.is(last + 1, "=") && (s.is(last + 2, "0") || s.is(last + 2, "true") || s.is(last + 2, "false")) &&
      s.is(last + 3, ">") && s.is(type - 1, ",")) {
    const size_t at = clause(last + 4);
    if (at == npos) return;
    out.push_back({s.begin(type - 1), s.begin(last + 3) - s.begin(type - 1), ""});
    out.push_back({s.begin(at), 0, requirement});
  } else if ((s.is(type - 1, ">") || s.is(type - 1, "static") || s.is(type - 1, "inline") || s.is(type - 1, "constexpr")) &&
             s.word(last + 1) && s.is(last + 2, "(")) {
    const size_t at = clause(last + 2);
    if (at == npos) return;
    replace_tokens(s, type, last, result, out);
    out.push_back({s.begin(at), 0, requirement});
  }
}

/* `S s = {1, 2};` names the fields. */
void designators(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (!s.is(i, "{") || d.hint.empty()) return;
  const size_t close = s.close(i);
  if (close == npos) return;
  std::vector<std::pair<std::string, bool>> fields; /* name, takes a list */
  for (size_t at = 0, comma; (comma = d.hint.find(',', at)) != npos; at = comma + 1) {
    std::string name = d.hint.substr(at, comma - at);
    const bool list = !name.empty() && name.back() == '{';
    if (list) name.pop_back();
    fields.emplace_back(name, list);
  }
  const auto list = elements(s, i, close);
  if (list.size() > fields.size()) return;
  for (size_t k = 0; k < list.size(); ++k) {
    if (s.is(list[k].first, ".") || fields[k].first.empty() || (fields[k].second && !s.is(list[k].first, "{"))) return;
  }
  for (size_t k = 0; k < list.size(); ++k) {
    out.push_back({s.begin(list[k].first), 0, "." + fields[k].first + "="});
  }
}

void defaulted_delete(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  const size_t open = s.parameters(i);
  const size_t c = open == npos ? npos : s.close(open);
  if (c == npos) return;
  const size_t after = s.after_qualifiers(c);
  if (s.is(after, ";")) out.push_back({s.end(after - 1), 0, " = delete"});
}

/* `std::less<int>` is `std::less<>`. */
void transparent_functor(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  while (s.is(j + 1, "::")) j += 2;
  if (!s.is(j + 1, "<")) return;
  size_t a = j + 2;
  for (int depth = 0; a < s.n && !s.is(a, ";"); ++a) {
    if (depth == 0 && (s.is(a, ">") || s.is(a, ">>"))) break;
    depth += s.is(a, "<") ? 1 : s.is(a, ">") ? -1 : s.is(a, ">>") ? -2 : 0;
  }
  /* `std::less<int>()` handed to an algorithm is left. */
  if (!(s.is(a, ">") || s.is(a, ">>")) || a == j + 2 || s.is(a + 1, "(")) return;
  out.push_back({s.begin(j + 2), s.end(a - 1) - s.begin(j + 2), ""});
}

/* A loop variable that is only read is a reference. */
void range_copy(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (!s.word(i) || !s.is(i + 1, ":")) return;
  if (d.message.find("const reference") != npos) {
    size_t from = i;
    bool constant = false;
    while (from > 0 && !s.is(from - 1, "(")) constant |= s.is(--from, "const");
    if (!constant) out.push_back({s.begin(from), 0, "const "});
  }
  out.push_back({s.begin(i), 0, "&"});
}

/* `std::find(s.begin(), s.end(), x)` is `s.find(x)`. */
void container_method(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t name = i;
  while (s.is(name + 1, "::")) name += 2;
  size_t open, close;
  if (!s.word(name) || !call_at(s, name, open, close)) return;
  const auto list = elements(s, open, close);
  if (list.size() != 3) return;
  const size_t from = list[0].first, end = list[0].second;
  if (end < from + 4 || !s.is(end, ")") || !s.is(end - 1, "(") || !s.is(end - 2, "begin") ||
      !(s.is(end - 3, ".") || s.is(end - 3, "->"))) {
    return;
  }
  replace_tokens(s, i, close,
                 s.slice(from, end - 4) + s.text(end - 3) + s.text(name) + "(" + s.slice(list[2].first, list[2].second) + ")",
                 out);
}

/* The call of `name` at or after `i` is replaced by its one argument. */
void drop_call(const Source &s, size_t i, const char *name, Fixes &out) {
  size_t j = i;
  while (s.is(j + 1, "::")) j += 2;
  size_t open, close;
  if (!s.is(j, name) || !call_at(s, j, open, close) || elements(s, open, close).size() != 1) return;
  out.push_back({s.begin(i), s.begin(open + 1) - s.begin(i), ""});
  out.push_back({s.begin(close), s.end(close) - s.begin(close), ""});
}

void useless_move(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (d.message.find("std::move") != npos && !in_template(s, i)) drop_call(s, i, "move", out);
}

void useless_conversion(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  while (s.is(j + 1, "::")) j += 2;
  size_t open, close;
  if (!call_at(s, j, open, close) || elements(s, open, close).size() != 1) return;
  const bool simple = s.unary_end(open + 1) == close - 1;
  if (simple) replace_tokens(s, i, close, between(s, open, close), out);
}

/* `TD::~TD() = default;` moves to the class. */
void trivial_destructor(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  while (j < s.n && !s.is(j, "~") && !(s.word(j) && s.text(j)[0] == '~')) ++j;
  std::string name;
  if (s.is(j, "~")) name = s.text(j + 1);
  else if (j < s.n) name = s.text(j).substr(1);
  const size_t open = s.parameters(i);
  const size_t c = open == npos ? npos : s.close(open);
  if (name.empty() || c == npos || !s.is(c + 1, ";")) return;
  for (size_t k = 0; k + 2 < s.n; ++k) {
    if (!s.is(k, name.c_str()) || !s.is(k + 1, "::")) continue;
    size_t at = k + 2;
    if (s.is(at, "~")) ++at;
    if (s.text(at) != name && s.text(at) != "~" + name) continue;
    if (s.is(at + 1, "(") && s.is(at + 2, ")") && s.is(at + 3, "=") && s.is(at + 4, "default") && s.is(at + 5, ";")) {
      out.push_back({s.begin(c + 1), 0, " = default"});
      replace_tokens(s, k, at + 5, "", out);
      return;
    }
  }
}

/* Takes a word that says nothing, with the space after it. */
void drop_word(const Source &s, size_t i, const char *word, Fixes &out) {
  if (s.is(i, word) && i + 1 < s.n) out.push_back({s.begin(i), s.begin(i + 1) - s.begin(i), ""});
}

/* `override` and `final` make `virtual` needless, and `final` `override`. */
void needless_virtual(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  if (starts(d.message, "'override' is redundant")) {
    for (size_t j = i; j < s.n && !s.is(j, ";") && !s.is(j, "{"); ++j) {
      if (s.is(j, "override")) return drop_word(s, j, "override", out);
    }
    return;
  }
  if (d.message.find("'virtual'") == npos) return;
  for (size_t j = i; j-- > 0 && !s.is(j, ";") && !s.is(j, "{") && !s.is(j, "}");) {
    if (s.is(j, "virtual")) return drop_word(s, j, "virtual", out);
  }
}

/* `sin(f)` of a `float` is `std::sin(f)`. */
void std_math(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = s.is(i, "::") ? i + 1 : i;
  if (!s.word(j) || !s.is(j + 1, "(")) return;
  replace_tokens(s, i, j, "std::" + s.text(j), out);
  include(s, "<cmath>", out);
}

/* `const` on a by-value parameter of a declaration says nothing. */
void parameter_const(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  for (size_t j = i; j < s.n && !s.is(j, ",") && !s.is(j, ")") && !s.is(j, ";"); ++j) {
    if (s.is(j, "<") && s.angle(j) != npos) j = s.angle(j);
    /* The parameter's own `const`: the one no `*` or `&` follows. */
    if (!s.is(j, "const")) continue;
    size_t k = j + 1;
    while (k < s.n && !s.is(k, ",") && !s.is(k, ")") && !s.is(k, "*") && !s.is(k, "&")) ++k;
    if (s.is(k, "*") || s.is(k, "&")) continue;
    out.push_back({s.begin(j), s.begin(j + 1) - s.begin(j), ""});
    return;
  }
}

/* `s.count(x) != 0`, `m.find(x) == m.end()` are `contains`. */
void container_contains(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t open, close;
  if (!(s.is(i, "count") || s.is(i, "find")) || !(s.is(i - 1, ".") || s.is(i - 1, "->")) || !call_at(s, i, open, close)) {
    return;
  }
  if (elements(s, open, close).size() != 1) return;
  const size_t from = object_start(s, i - 2);
  if (from == npos) return;
  const std::string object = s.slice(from, i - 1);
  /* The other side: `0`, `npos` or the object's `end()`. */
  size_t first = from, last = close;
  std::string op, other;
  auto side = [&](size_t a, size_t &b) {
    if (s.is(a, "0") || s.is(a, "1")) {
      b = a;
      return std::string(s.text(a));
    }
    for (size_t k = a; k < a + 8 && k < s.n; ++k) {
      if (s.is(k, "npos") || (s.is(k, "end") && s.is(k + 1, "(") && s.is(k + 2, ")"))) {
        if (!(s.is(k, "npos") || s.is(k - 1, ".") || s.is(k - 1, "->"))) break;
        b = s.is(k, "npos") ? k : k + 2;
        return std::string("end");
      }
      if (!(s.word(k) || s.is(k, "::") || s.is(k, ".") || s.is(k, "->") || s.is(k, "<") || s.is(k, ">"))) break;
    }
    return std::string();
  };
  const std::string next = s.text(close + 1);
  if (s.precedence(next) == 5 || s.precedence(next) == 6) {
    op = next;
    other = side(close + 2, last);
    if (other.empty()) return;
  } else if (from >= 2 && (s.precedence(s.text(from - 1)) == 5 || s.precedence(s.text(from - 1)) == 6) &&
             (s.is(from - 2, "0") || s.is(from - 2, "1"))) {
    op = s.text(from - 1);
    if (op == "<") op = ">";
    else if (op == ">") op = "<";
    else if (op == "<=") op = ">=";
    else if (op == ">=") op = "<=";
    other = s.text(from - 2);
    first = from - 2;
  }
  const bool find = s.is(i, "find");
  bool negated = false;
  if (op.empty()) {
    if (find) return;
  } else if (find) {
    if (other != "end" || (op != "==" && op != "!=")) return;
    negated = op == "==";
  } else if (other == "0" && (op == "!=" || op == ">")) {
    negated = false;
  } else if (other == "0" && (op == "==" || op == "<=")) {
    negated = true;
  } else if (other == "1" && op == ">=") {
    negated = false;
  } else if (other == "1" && op == "<") {
    negated = true;
  } else {
    return;
  }
  if (first != from) out.push_back({s.begin(first), s.begin(from) - s.begin(first), ""});
  if (negated) out.push_back({s.begin(from), 0, "!"});
  replace_tokens(s, i, i, "contains", out);
  if (last != close) out.push_back({s.end(close), s.end(last) - s.end(close), ""});
}

/* `if (p) delete p;` needs no `if`. */
void null_delete(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "if") || !s.is(i + 1, "(")) return;
  const size_t c = s.close(i + 1);
  if (c == npos) return;
  const bool braced = s.is(c + 1, "{");
  const size_t body = braced ? c + 2 : c + 1;
  if (!s.is(body, "delete")) return;
  const size_t semi = find_statement_end(s.t, body);
  if (semi == npos) return;
  if (braced && !s.is(semi + 1, "}")) return;
  const size_t end = braced ? semi + 1 : semi;
  if (s.is(end + 1, "else") || (i > 0 && s.is(i - 1, "else"))) return;
  out.push_back({s.begin(i), s.begin(body) - s.begin(i), ""});
  if (braced) out.push_back({s.begin(end), end + 1 < s.n ? s.begin(end + 1) - s.begin(end) : 1, ""});
}

void duplicate_include(const SourceBuffer &buf, Diagnostic &d) {
  const size_t at = buf.offset_of(d.line, 1);
  if (at == 0 || at >= buf.text.size() || buf.text[at] != '#') return;
  size_t eol = buf.text.find('\n', at);
  if (eol == npos) eol = buf.text.size();
  d.fixes.push_back({at - 1, eol - at + 1, ""});
}

/* A group of `#define NAME 1` lines as an enum; `lines` are theirs. */
void macro_enum(const SourceBuffer &buf, const std::vector<uint32_t> &lines, Diagnostic &d) {
  static const std::regex define("^(#[ \t]*define[ \t]+)([A-Za-z_]\\w*)([ \t]+)(\\(?-?[ \t]*(0[xX][0-9a-fA-F']+|[0-9][0-9']*)[uUlL]*\\)?|'[^'\\\\]')([ \t]*(//.*|/\\*.*\\*/[ \t]*)?)\r?$");
  Fixes out;
  for (size_t k = 0; k < lines.size(); ++k) {
    const std::string text(buf.line_text(lines[k]));
    std::smatch m;
    /* Lines between would end up inside the braces. */
    if (!std::regex_search(text, m, define) || (k > 0 && lines[k] != lines[k - 1] + 1)) return;
    const size_t at = buf.offset_of(lines[k], 1);
    out.push_back({at, static_cast<size_t>(m.length(1)), k == 0 ? "enum {\n" : ""});
    out.push_back({at + m.position(2) + m.length(2), 0, " ="});
    if (k + 1 < lines.size()) out.push_back({at + m.position(4) + m.length(4), 0, ","});
  }
  if (lines.empty() || lines.back() >= buf.line_count()) return;
  out.push_back({buf.offset_of(lines.back() + 1, 1), 0, "};\n"});
  d.fixes = out;
}

/* Gives every enumerator a value, or takes the needless ones away. */
void enum_values(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  size_t open = i;
  while (open < s.n && !s.is(open, "{") && !s.is(open, ";")) ++open;
  if (!s.is(open, "{")) {
    /* Reported on the initializer: the braces are behind it. */
    open = i;
    while (open > 0 && !s.is(open, "{")) --open;
  }
  const size_t close = s.close(open);
  if (close == npos) return;
  const auto list = elements(s, open, close);
  if (d.message.find("not consistent") != npos) {
    long long next = 0;
    std::vector<std::pair<size_t, long long>> missing;
    for (const auto &e : list) {
      if (e.first == e.second) {
        missing.emplace_back(e.first, next++);
      } else {
        if (e.second != e.first + 2 || !s.is(e.first + 1, "=")) return;
        char *end = nullptr;
        const std::string &value = s.text(e.first + 2);
        next = std::strtoll(value.c_str(), &end, 0) + 1;
        if (end == value.c_str() || *end != '\0') return;
      }
    }
    for (const auto &m : missing) out.push_back({s.end(m.first), 0, " = " + std::to_string(m.second)});
  } else if (d.message.find("zero initial value") != npos) {
    if (!list.empty() && list[0].second == list[0].first + 2) {
      out.push_back({s.end(list[0].first), s.end(list[0].second) - s.end(list[0].first), ""});
    }
  } else if (d.message.find("sequential initial value") != npos) {
    for (size_t k = 1; k < list.size(); ++k) {
      if (list[k].second > list[k].first) {
        out.push_back({s.end(list[k].first), s.end(list[k].second) - s.end(list[k].first), ""});
      }
    }
  }
}

/* `1[a]` is `a[1]`. */
void array_index(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t open = i;
  while (open < s.n && open < i + 4 && !s.is(open, "[")) ++open;
  if (!s.is(open, "[") || open == 0) return;
  const size_t c = s.close(open);
  const size_t base = object_start(s, open - 1);
  if (c == npos || base == npos || c == open + 1) return;
  swap_tokens(s, base, open - 1, open + 1, c - 1, out);
}

/* A pointer parameter that is only read through points to const, in every
   declaration of the function. */
void pointer_to_const(const Source &s, size_t i, const Diagnostic &d, Fixes &out) {
  const auto q = quoted(d.message);
  if (q.empty() || !s.is(i, q[0].c_str())) return;
  int depth = 0;
  size_t open = npos, index = 0;
  for (size_t j = i; j-- > 0;) {
    if (s.is(j, ")") || s.is(j, "]") || s.is(j, ">")) ++depth;
    else if (s.is(j, "(") || s.is(j, "[") || s.is(j, "<")) {
      if (depth == 0) {
        if (s.is(j, "(")) open = j;
        break;
      }
      --depth;
    } else if (depth == 0 && s.is(j, ",")) {
      ++index;
    } else if (s.is(j, ";") || s.is(j, "{")) {
      break;
    }
  }
  if (open == npos || open < 2 || !s.word(open - 1)) return;
  const std::string &function = s.text(open - 1);
  const size_t count = elements(s, open, s.close(open)).size();
  for (size_t k = 0; k + 1 < s.n; ++k) {
    if (!s.is(k, function.c_str()) || !s.is(k + 1, "(") || s.is(k - 1, ".") || s.is(k - 1, "->")) continue;
    if (!(s.word(k - 1) || s.is(k - 1, "*") || s.is(k - 1, "&") || s.is(k - 1, "::") || s.is(k - 1, ">"))) continue;
    if (s.is(k - 1, "return")) continue;
    const size_t c = s.close(k + 1);
    if (c == npos) return;
    const auto list = elements(s, k + 1, c);
    if (list.size() != count || index >= list.size()) continue;
    size_t from = list[index].first;
    while (s.is(from, "[") && s.is(from + 1, "[")) from = s.close(from) + 1;
    bool constant = false;
    for (size_t j = from; j <= list[index].second && !s.is(j, "*") && !s.is(j, "["); ++j) constant |= s.is(j, "const");
    if (!constant) out.push_back({s.begin(from), 0, "const "});
  }
}

void repeated_access(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!(s.is(i, "public") || s.is(i, "private") || s.is(i, "protected")) || !s.is(i + 1, ":")) return;
  size_t to = s.end(i + 1);
  if (to < s.buf.text.size() && std::isspace(static_cast<unsigned char>(s.buf.text[to]))) ++to;
  out.push_back({s.begin(i), to - s.begin(i), ""});
}

/* Every operand in [from, to] is a name declared with `type`, or a number
   where the type is `int`. */
bool already(const Source &s, size_t from, size_t to, size_t type, size_t type_end) {
  std::vector<std::string> spelled;
  for (size_t k = type; k <= type_end; ++k) spelled.push_back(s.text(k));
  const bool integer = spelled == std::vector<std::string>{"int"};
  bool named = false;
  for (size_t k = from; k <= to; ++k) {
    if (s.word(k)) {
      if (!declared_with(s, k, spelled)) return false;
      named = true;
    } else if (s.t[k].kind == EDG_TOK_NUMBER) {
      if (!integer) return false;
      named = true;
    } else if (!(s.is(k, "+") || s.is(k, "-") || s.is(k, "*") || s.is(k, "/") || s.is(k, "(") || s.is(k, ")"))) {
      return false;
    }
  }
  return named;
}

/* A cast to the type the operand has goes. */
void redundant_cast(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (in_template(s, i)) return;
  if (s.is(i + 1, "<")) {
    const size_t a = s.angle(i + 1);
    if (a == npos || a < i + 3 || !s.is(a + 1, "(") || s.is(i, "reinterpret_cast") || !ends(s.text(i), "_cast")) return;
    const size_t c = s.close(a + 1);
    if (c == npos || !already(s, a + 2, c - 1, i + 2, a - 1)) return;
    const bool simple = s.unary_end(a + 2) == c - 1;
    out.push_back({s.begin(i), s.begin(simple ? a + 2 : a + 1) - s.begin(i), ""});
    if (simple) out.push_back({s.begin(c), s.t[c].len, ""});
  } else if (s.word(i) && s.is(i + 1, "(")) {
    const size_t c = s.close(i + 1);
    if (c == npos || c != i + 3 || !already(s, i + 2, i + 2, i, i)) return;
    out.push_back({s.begin(i), s.begin(i + 2) - s.begin(i), ""});
    out.push_back({s.begin(c), 1, ""});
  } else if (s.known_cast(i) || s.cast_at(i)) {
    const size_t c = s.close(i);
    const size_t e = s.unary_end(c + 1);
    if (e == npos || !already(s, c + 1, e, i + 1, c - 1)) return;
    out.push_back({s.begin(i), s.begin(c + 1) - s.begin(i), ""});
  }
}

/* A `return;` or `continue;` at the very end goes. */
void redundant_jump(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!(s.is(i, "return") || s.is(i, "continue")) || !s.is(i + 1, ";") || i + 2 >= s.n) return;
  if (!(s.is(i - 1, ";") || s.is(i - 1, "{") || s.is(i - 1, "}"))) return;
  out.push_back({s.begin(i), s.begin(i + 2) - s.begin(i), ""});
}

void repeated_dereference(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (s.is(i, "*") && (s.is(i - 1, "*") || s.is(i + 1, "*") || s.is(i + 1, "("))) replace_tokens(s, i, i, "", out);
}

void redundant_inline(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  while (j < s.n && j < i + 6 && !s.is(j, "inline") && !s.is(j, "(") && !s.is(j, ";")) ++j;
  if (!s.is(j, "inline")) {
    for (j = i; j > 0 && !s.is(j, "inline") && !s.is(j - 1, ";") && !s.is(j - 1, "{") && !s.is(j - 1, "}");) --j;
  }
  drop_word(s, j, "inline", out);
}

void redundant_typename(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  drop_word(s, i, "typename", out);
}

void redundant_parentheses(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "(")) return;
  const size_t c = s.close(i);
  if (c == npos) return;
  auto glue = [&](size_t a, size_t b) {
    const std::string &text = s.buf.text;
    auto word = [&](size_t k) { return k < text.size() && (std::isalnum(static_cast<unsigned char>(text[k])) || text[k] == '_'); };
    return a > 0 && word(a - 1) && word(b);
  };
  out.push_back({s.begin(i), 1, glue(s.begin(i), s.begin(i) + 1) ? " " : ""});
  out.push_back({s.begin(c), 1, glue(s.begin(c), s.begin(c) + 1) ? " " : ""});
}

/* `s.data()[0]` is `s[0]`. */
void subscript_data(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  while (j < s.n && j < i + 6 && !s.is(j, "data")) ++j;
  if (!s.is(j, "data") || !s.is(j + 1, "(") || !s.is(j + 2, ")") || !s.is(j + 3, "[")) return;
  if (s.is(j - 1, ".")) out.push_back({s.begin(j - 1), s.end(j + 2) - s.begin(j - 1), ""});
}

/* `a.compare(b) == 0` is `a == b`. */
void string_equality(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  size_t j = i;
  while (j < s.n && !s.is(j, "compare") && !s.is(j, ";")) ++j;
  size_t open, close;
  if (!s.is(j, "compare") || !(s.is(j - 1, ".") || s.is(j - 1, "->")) || !call_at(s, j, open, close)) return;
  if (elements(s, open, close).size() != 1) return;
  const size_t from = object_start(s, j - 2);
  if (from == npos) return;
  std::string left = s.slice(from, j - 2), right = between(s, open, close);
  if (s.is(j - 1, "->")) left = "*" + left;
  bool strings = true;
  for (size_t k = open + 1; k < close; ++k) strings = strings && s.t[k].kind == EDG_TOK_STRING;
  if (!strings && s.binary_end(open + 1, 6) != close - 1) right = "(" + right + ")";
  if (s.is(close + 1, "==") && s.is(close + 2, "0")) {
    replace_tokens(s, from, close + 2, left + " == " + right, out);
  } else if (s.is(close + 1, "!=") && s.is(close + 2, "0")) {
    replace_tokens(s, from, close + 2, left + " != " + right, out);
  }
}

/* `delete p.release();` is `p = nullptr;`. */
void delete_release(const Source &s, size_t i, const Diagnostic &, Fixes &out) {
  if (!s.is(i, "delete")) return;
  const size_t semi = find_statement_end(s.t, i);
  if (semi == npos || semi < i + 6 || !s.is(semi - 1, ")") || !s.is(semi - 2, "(") || !s.is(semi - 3, "release") ||
      !s.is(semi - 4, ".") || object_start(s, semi - 5) != i + 1) {
    return;
  }
  out.push_back({s.begin(i), s.begin(i + 1) - s.begin(i), ""});
  replace_tokens(s, semi - 4, semi - 1, " = nullptr", out);
}

void redundant_boolean_if(const Source &s, size_t i, Fixes &out) {
  size_t keyword = i;
  while (keyword > 0 && !s.is(keyword, "if")) --keyword;
  if (!s.is(keyword + 1, "(") || !(s.is(keyword + 2, "false") || s.is(keyword + 2, "true")) || !s.is(keyword + 3, ")")) return;
  if (keyword > 0 && s.is(keyword - 1, "else")) return;
  const size_t body = keyword + 4;
  const size_t end = s.is(body, "{") ? s.close(body) : find_statement_end(s.t, body);
  if (end == npos) return;
  const bool other = s.is(end + 1, "else");
  const size_t other_end = !other ? end : s.is(end + 2, "{") ? s.close(end + 2) : find_statement_end(s.t, end + 2);
  if (other_end == npos) return;
  if (s.is(keyword + 2, "true")) {
    out.push_back({s.begin(keyword), s.begin(body) - s.begin(keyword), ""});
    if (other) out.push_back({s.end(end), s.end(other_end) - s.end(end), ""});
  } else if (other) {
    out.push_back({s.begin(keyword), s.begin(end + 2) - s.begin(keyword), ""});
  } else {
    replace_tokens(s, keyword, end, "", out);
  }
}

/* Initializers that say nothing leave a constructor's list, with the commas,
   and the `:` when none stays.  The edits of one list's findings do not
   overlap. */
void drop_initializers(const Source &s, std::vector<Diagnostic> &diags) {
  struct Item {
    size_t colon;
    std::vector<std::pair<size_t, size_t>> list; /* first and last token */
    std::vector<std::pair<size_t, size_t>> gone; /* index in list, diagnostic */
  };
  std::vector<Item> items;
  for (size_t n = 0; n < diags.size(); ++n) {
    Diagnostic &d = diags[n];
    if (d.check != "readability-redundant-member-init" || !d.fixes.empty()) continue;
    const size_t i = s.at(s.buf.offset_of(d.line, d.col));
    if (i == npos) continue;
    size_t colon = i;
    while (colon > 0 && !(s.is(colon, ":") && s.is(colon - 1, ")")) && !s.is(colon, ";") &&
           !(s.is(colon, "noexcept") && s.is(colon + 1, ":"))) {
      --colon;
    }
    if (s.is(colon, "noexcept")) ++colon;
    if (!s.is(colon, ":")) continue;
    Item item{colon, {}, {}};
    for (size_t j = colon + 1; j < s.n;) {
      size_t k = j;
      while (s.word(k) || s.is(k, "::")) ++k;
      if (s.is(k, "<") && s.angle(k) != npos) k = s.angle(k) + 1;
      if (!s.is(k, "(") && !s.is(k, "{")) break;
      const size_t c = s.close(k);
      if (c == npos) break;
      item.list.emplace_back(j, c);
      if (!s.is(c + 1, ",")) break;
      j = c + 2;
    }
    auto found = std::find_if(items.begin(), items.end(), [&](const Item &x) { return x.colon == colon; });
    if (found == items.end()) found = items.insert(items.end(), item);
    for (size_t k = 0; k < found->list.size(); ++k) {
      if (found->list[k].first <= i && i <= found->list[k].second) found->gone.emplace_back(k, n);
    }
  }
  for (const Item &item : items) {
    const auto &list = item.list;
    std::vector<bool> gone(list.size(), false);
    for (const auto &g : item.gone) gone[g.first] = true;
    size_t kept = 0; /* the first that stays */
    while (kept < list.size() && gone[kept]) ++kept;
    for (const auto &g : item.gone) {
      const size_t k = g.first;
      size_t from, to;
      if (kept == list.size()) {
        from = k == 0 ? s.end(item.colon - 1) : s.end(list[k - 1].second);
        to = s.end(list[k].second);
      } else if (k > kept) {
        from = s.end(list[k - 1].second);
        to = s.end(list[k].second);
      } else {
        from = s.begin(list[k].first);
        to = s.begin(list[k + 1].first);
      }
      diags[g.second].fixes.push_back({from, to - from, ""});
    }
  }
}
