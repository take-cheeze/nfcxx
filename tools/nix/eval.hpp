// What "nfcxx nix" adds to the interpreter of the language (nfcast-nix, lib/ast/nix, docs/notes/nfcast-nix.md): the store, the settings, and
// which files an expression may read.
#pragma once
#include "nfcast_nix_impl.hpp"
#include "store.hpp"

State &nixState();     // the interpreter of this process
void makeBuiltins();
void watchCalls();     // as the settings say
void profileDone();
void debugStop(EvalError *e, const Str &why);   // repl.cpp: for an error, or anywhere
extern std::function<void(const StrSet &wanted)> buildPaths;   // "drv!out" or paths; set by build.cpp
// builds what a string refers to (import from derivation), and gives it with the paths in place of their placeholders
Str realiseCtx(const CtxSet &ctx, Str s = "");
Str copyToStore(const Str &path);
const Str *virtualFile(const Str &path);        // <nix/...>
void checkAccess(const Str &path);              // pure evaluation reads the store only
bool mayRead(const Str &p);
void checkUri(const Str &uri);                  // restrict-eval
void allowPath(const Str &p);
