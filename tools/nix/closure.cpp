// builtins.fetchClosure (docs/notes/nix.md, "fetchClosure"): a store path with all that it refers to, from the binary cache that the
// expression names. There with the experimental feature fetch-closure only, as in Nix.
#include "build.hpp"
#include "eval.hpp"

static void fetchClosure(Value **a, Pos p, Value &o) {
  std::optional<Str> url, from, to;
  bool wantCopy = false;   // toPath = "": to be told what it is
  std::optional<bool> input;
  for (auto *x : forceAttrs(*a[0], p)->sorted()) {
    auto &k = symName(x->name);
    CtxSet c;
    auto path = [&] {
      force(*x->v, x->pos);
      Str r = coerceStr(*x->v, c, x->pos, false, false);
      if (!isStorePath(r)) throw EvalError("path '" + r + "' is not in the Nix store", x->pos);
      return r;
    };
    if (k == "fromPath") from = path();
    else if (k == "toPath") {
      force(*x->v, x->pos);
      if (x->v->tag() == tString && x->v->sv().empty()) wantCopy = true;
      else to = path();
    } else if (k == "fromStore") url = forceStrNoCtx(*x->v, x->pos);
    else if (k == "inputAddressed") input = forceBool(*x->v, x->pos);
    else throw EvalError("attribute '" + k + "' isn't supported in call to 'fetchClosure'", x->pos);
  }
  for (auto &[k, there] : {std::pair("fromPath", from.has_value()), std::pair("fromStore", url.has_value())})
    if (!there) throw EvalError(Str("attribute '") + k + "' is missing in call to 'fetchClosure'", p);
  const bool inputAddressed = input.value_or(false);
  if (inputAddressed && (to || wantCopy))
    throw EvalError("attribute 'inputAddressed' is set to true, but 'toPath' is also set. Please remove one of them", p);
  if (!startsWith(*url, "http://") && !startsWith(*url, "https://")) throw EvalError("'fetchClosure' only supports http:// and https:// stores", p);
  if (url->find('?') != Str::npos) throw EvalError("'fetchClosure' does not support URL query parameters (in '" + *url + "')", p);
  checkUri(*url);
  while (endsWith(*url, "/")) url->pop_back();

  // the result of rewriting is known by its contents, so it is compared with what the expression says, and nobody's signature is needed
  auto rewrite = [&] {
    Str is = rewriteFromCache(*url, *from);
    if (!to) throw EvalError("rewriting '" + *from + "' to a content-addressed path gives '" + is + "': set this as 'toPath' in the call to 'fetchClosure'", p);
    if (is != *to) throw EvalError("rewriting '" + *from + "' to a content-addressed path gives '" + is + "', but 'toPath' says '" + *to + "'", p);
  };
  if (wantCopy || (to && *to != *from && !store.valid(*to))) rewrite();
  const Str &want = to ? *to : *from;
  if (!store.valid(want)) fetchFromCache(*url, {want});
  const Str how = store.query(want)->ca;
  const bool ca = !how.empty();
  if (to && ca && !startsWith(how, "fixed:r:sha256:")) rewrite();   // a file by its own hash: the form that is meant has another path
  if (!ca && !inputAddressed)
    throw EvalError("the '" + Str(to ? "toPath" : "fromPath") + "' value '" + want + "' is input-addressed, but 'inputAddressed' is set to 'false' "
                    "(default). "
                    "To fetch an input-addressed store path, add 'inputAddressed = true;'; the users then need to trust a public key of the binary "
                    "cache, which content-addressed paths do not need", p);
  if (ca && inputAddressed)
    throw EvalError("the store object referred to by 'fromPath' at '" + want + "' is not input-addressed, but 'inputAddressed' is set to 'true'. "
                    "Remove the 'inputAddressed' attribute to expect 'fromPath' to be content-addressed", p);
  o.mkStr(want, CtxSet{want});
}
void registerClosure(AttrsBuilder &b) {
  if (conf.feature("fetch-closure")) addPrimOp(b, "fetchClosure", 1, fetchClosure);
}
