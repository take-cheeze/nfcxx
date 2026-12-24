// The parts of "nfcxx nix" that are written in Ruby (docs/notes/nix.md, "Ruby parts"): one process, scripts/nfcxx-nix-helper,
// started when it is first needed.
#pragma once
#include "util.hpp"

extern Str toolPath;   // this program, on the host

// Has WHAT done there. Serves the helper's requests meanwhile, whose errors come back through here as they were thrown.
Json helperCall(const Str &what, Json args);
// What the helper may ask for, by name
using HelperOp = std::function<Json(const Json &)>;
extern std::map<Str, HelperOp> helperOps;
// Ends the helper, if there is one: before this process becomes another program or exits
void helperEnd();
extern bool helperApart;   // before its start: in a process group of its own
