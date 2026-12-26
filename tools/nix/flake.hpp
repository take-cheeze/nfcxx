// Fetchers, flake references, lock files (docs/notes/nix.md, "Flakes"): most of it is in scripts/nfcxx-nix-{ref,fetch,lock}.rb.
#pragma once
#include "eval.hpp"

// An input is described by the attributes of a flake reference: {"type": "github", "owner": ...}
using Input = Json;
struct Fetched {
  Str path;       // in the store
  Input locked;   // the attributes that name exactly this content (without narHash and lastModified when a tree is dirty)
  Json info;      // extra attributes for sourceInfo: dirtyRev, dirtyShortRev
};
Input parseRef(const Str &ref, const Str &base, bool search = false);
Str showRef(const Input &in);
Json inputCall(const char *what, const Input &in);   // WHAT of the helper for one input
Input resolveRef(const Input &in);   // through the registries
Fetched fetchInput(const Input &in, bool verify = false);
Str publicKeysText(Value &v, Pos p);   // the list of an input as the text that it is kept as
Fetched fetchedFrom(const Json &j);
void registerFetchOps();
void sourceInfo(const Fetched &f, AttrsBuilder &b, bool git = false);
Str downloadFile(const Str &url, const Str &dest, Json *immutable = nullptr, Str *effective = nullptr);   // returns the headers; EFFECTIVE: the URL after redirects
void registerDownloadOps();
void earlyEnd();   // waits for downloads that were started early and not used, and deletes them
void fetchEarly(const std::vector<Input> &in);   // starts what fetchInput() will need to download for these
Str unpackArchive(const Str &file, const Str &dir, int64_t *lastModified);

struct LockNode;
struct LockEdge {
  std::shared_ptr<LockNode> node;   // or null: follows
  Strs follows;
};
struct LockNode {
  Input locked;
  std::map<Str, LockEdge> inputs;
};
std::shared_ptr<LockNode> lockTree(const Json &lock);
struct LockFlags {
  bool update = true, write = true, recreate = false, commit = false, strict = false;
  std::set<Strs> updates;
  std::map<Strs, Str> overrides;
  Str reference, output;   // lock files to use in place of the flake's, for reading and for writing
};
struct LockedFlake {
  Input original;
  Fetched src;
  Str dir, description;
  Json lock;
};
LockedFlake lockFlake(const Input &ref, const LockFlags &f);
Str flakeFingerprint(const LockedFlake &f);   // as "nix flake metadata" shows it; "" for a flake without one
void callFlake(const LockedFlake &f, Value &out);

// --- registries (registry.cpp, scripts/nfcxx-nix-registry.rb) ---
// --override-flake FROM TO and, with FROM "", --inputs-from TO
void registryFlags(const std::vector<std::pair<Str, Str>> &flags);
void registryCommand(const Strs &args, const Str &file);   // nix registry ARGS...
void flakeClone(const Str &ref, const Str &dest);
void flakePrefetchInputs(const LockedFlake &f);
