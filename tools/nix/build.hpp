// Making store paths exist (docs/notes/nix.md, "Building"): from a binary cache when it has them, by a sandboxed build otherwise.
#pragma once
#include "store.hpp"

struct BuildOpts {
  bool dryRun = false, rebuild = false;
};
void realise(const StrSet &want, const BuildOpts &o = {});   // "drv!output" or plain store paths
Str buildLog(const Str &drv);                                // the kept log, or ""
void unzstd(const Str &from, const Str &to);                  // files
