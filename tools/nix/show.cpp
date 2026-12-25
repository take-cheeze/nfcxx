// "nix-instantiate --parse": expressions as text, in the form that stock Nix gives them (docs/notes/nix.md, "The old commands")
#include <algorithm>

#include "old.hpp"

static Str show(Expr *e);
static Str path(const std::vector<AttrName> &l) {
  Str r;
  for (auto &n : l) r += (r.empty() ? "" : ".") + (n.sym ? printName(symName(n.sym)) : "\"${" + show(n.e) + "}\"");
  return r;
}
static Str binds(ExprAttrs *a) {   // each ends with "; "
  std::vector<std::pair<Str, ExprAttrs::Def *>> l;
  for (auto &[k, d] : a->attrs) l.push_back({symName(k), &d});
  std::sort(l.begin(), l.end());
  Str own, plain;
  std::map<uint32_t, Str> from;
  for (auto &[n, d] : l) {
    const Str name = printName(n);
    if (d->kind == ExprAttrs::Inherited) own += " " + name;
    else if (d->kind == ExprAttrs::Plain) plain += name + " = " + show(d->e) + "; ";
    else from[dynamic_cast<ExprFrom *>(dynamic_cast<ExprSelect *>(d->e)->e)->idx] += " " + name;
  }
  Str r = own.empty() ? "" : "inherit" + own + "; ";
  for (auto &[i, names] : from) r += "inherit (" + show(a->froms[i]) + ")" + names + "; ";
  r += plain;
  for (auto &d : a->dyn) r += "\"${" + show(d.name) + "}\" = " + show(d.value) + "; ";
  return r;
}
static Str call(ExprCall *c) {   // without the parentheses: "(f a) b" is one call
  auto *in = dynamic_cast<ExprCall *>(c->f);
  Str r = in ? call(in) : show(c->f);
  for (auto *a : c->args) r += " " + show(a);
  return r;
}
static Str show(Expr *e) {
  if (auto *x = dynamic_cast<ExprConst *>(e)) return printValue(x->v);
  if (auto *x = dynamic_cast<ExprVar *>(e)) return printName(symName(x->name));
  if (auto *x = dynamic_cast<ExprSelect *>(e)) return "(" + show(x->e) + ")." + path(x->path) + (x->def ? " or (" + show(x->def) + ")" : "");
  if (auto *x = dynamic_cast<ExprHasAttr *>(e)) return "((" + show(x->e) + ") ? " + path(x->path) + ")";
  if (auto *x = dynamic_cast<ExprAttrs *>(e)) return Str(x->rec ? "rec " : "") + "{ " + binds(x) + "}";
  if (auto *x = dynamic_cast<ExprLet *>(e)) return "(let " + binds(x->attrs) + "in " + show(x->body) + ")";
  if (auto *x = dynamic_cast<ExprList *>(e)) {
    Str r = "[ ";
    for (auto *i : x->e) r += "(" + show(i) + ") ";
    return r + "]";
  }
  if (auto *x = dynamic_cast<ExprLambda *>(e)) {
    Str r = "(";
    if (x->hasFormals) {
      std::map<Str, Str> l;
      for (auto &f : x->formals) l[symName(f.name)] = printName(symName(f.name)) + (f.def ? " ? " + show(f.def) : "");
      Strs all;
      for (auto &[n, t] : l) all.push_back(t);
      if (x->ellipsis) all.push_back("...");
      r += "{ " + joinStr(", ", all) + " }" + (x->arg ? " @ " : "");
    }
    return r + (x->arg ? printName(symName(x->arg)) : "") + ": " + show(x->body) + ")";
  }
  if (auto *x = dynamic_cast<ExprCall *>(e)) return "(" + call(x) + ")";
  if (auto *x = dynamic_cast<ExprWith *>(e)) return "(with " + show(x->attrs) + "; " + show(x->body) + ")";
  if (auto *x = dynamic_cast<ExprIf *>(e)) return "(if " + show(x->c) + " then " + show(x->t) + " else " + show(x->f) + ")";
  if (auto *x = dynamic_cast<ExprAssert *>(e)) return "assert " + show(x->c) + "; " + show(x->body);
  if (auto *x = dynamic_cast<ExprInterp *>(e)) {
    Strs l;
    for (auto *i : x->e) l.push_back(show(i));
    return "(" + joinStr(" + ", l) + ")";
  }
  if (dynamic_cast<ExprCurPos *>(e)) return "__curPos";
  auto *x = dynamic_cast<ExprOp *>(e);
  if (!x) throw Error("an expression that cannot be shown");
  const Str a = show(x->a), b = x->b ? show(x->b) : "";
  auto in = [&](const char *op) { return "(" + a + " " + op + " " + b + ")"; };
  switch (x->op) {
    case oNot: return "(! " + a + ")";
    case oNeg: return "(__sub 0 " + a + ")";
    case oSub: return "(__sub " + a + " " + b + ")";
    case oMul: return "(__mul " + a + " " + b + ")";
    case oDiv: return "(__div " + a + " " + b + ")";
    case oLt: return "(__lessThan " + a + " " + b + ")";
    case oLe: return "(! (__lessThan " + b + " " + a + "))";
    case oGt: return "(__lessThan " + b + " " + a + ")";
    case oGe: return "(! (__lessThan " + a + " " + b + "))";
    case oEq: return in("==");
    case oNeq: return in("!=");
    case oAnd: return in("&&");
    case oOr: return in("||");
    case oImpl: return in("->");
    case oUpdate: return in("//");
    case oConcat: return in("++");
    default: return in("+");
  }
}
Str showExpr(Expr *e) { return show(e); }
