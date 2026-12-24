// The JSON of compiled Ruby programs (mrbrt_json.h) by nfcpoly's parser and string quoting (lib/poly/nfcpoly_json.hpp).
#include "mrbrt_json.h"
#include "../../../lib/poly/nfcpoly_json.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <utility>

namespace {
using namespace nfcpoly;
struct Doc {
  detail::JsonDoc doc;
  std::vector<std::pair<std::uint32_t, std::string>> wide;
};

void *parse(const char *text, size_t len, char *error, size_t error_size) {
  Doc *d = nullptr;
  try {
    d = new Doc;
    std::string_view in(text, len);
    detail::JsonParser p{in, 0, &d->doc, {}, {}, detail::JsonParser::Plain, &d->wide};
    p.value(0);
    p.ws();
    if (p.p != in.size()) p.unexpected();
    return d;
  } catch (const std::exception &e) {
    std::snprintf(error, error_size, "%s", e.what());
  }
  delete d;
  return nullptr;
}

void node(const void *doc, unsigned long i, MrbbcJsonNode *out) {
  const Doc *d = static_cast<const Doc *>(doc);
  const detail::JNode &x = d->doc.nodes[i];
  *out = MrbbcJsonNode();
  out->type = x.t;
  if (x.t == Json::Int) out->i = x.u.i;
  if (x.t == Json::Arr || x.t == Json::Obj) out->n = static_cast<unsigned long>(x.u.n);
  if (x.t == Json::Str) {
    out->str = d->doc.bytes.data() + x.u.s.off;
    out->len = x.u.s.len;
  }
  if (x.t == Json::Num) {
    out->d = x.u.d;
    auto w = std::lower_bound(d->wide.begin(), d->wide.end(), i, [](const auto &a, unsigned long n) { return a.first < n; });
    if (w != d->wide.end() && w->first == i) {
      out->type = MRBBC_JSON_BIG;
      out->str = w->second.data();
      out->len = w->second.size();
    }
  }
}

void done(void *doc) { delete static_cast<Doc *>(doc); }

char *quote(const char *text, size_t len, size_t *out_len) {
  std::string out;
  detail::json_quote(out, std::string_view(text, len));
  char *p = static_cast<char *>(std::malloc(out.size() + 1));
  if (p != nullptr) std::memcpy(p, out.c_str(), out.size() + 1);
  *out_len = out.size();
  return p;
}

const MrbbcJsonHost host = {parse, node, done, quote};
const bool registered = (mrbbc_json_host = &host, true);
}  // namespace
static_assert(static_cast<int>(MRBBC_JSON_OBJ) == static_cast<int>(nfcpoly::Json::Obj), "the node types are nfcpoly's");
