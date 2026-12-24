// Fetchers, flake references, lock files (docs/notes/nix.md, "Flakes").
#pragma once
#include "eval.hpp"

// An input is described by the attributes of a flake reference: {"type": "github", "owner": ...}
using Input = Json;
struct Fetched {
  Str path;       // in the store
  Input locked;   // the attributes that name exactly this content (without narHash and lastModified when a tree is dirty)
  Json info;      // extra attributes for sourceInfo: dirtyRev, dirtyShortRev
};
Input parseRef(const Str &ref, const Str &baseDir, bool searchUp = false);
Input indirectRef(const Str &id);
Str showRef(const Input &in);
Input resolveRef(const Input &in);   // through the registries
Fetched fetchInput(const Input &in);
void sourceInfo(const Fetched &f, AttrsBuilder &b, bool git = false);
Str downloadFile(const Str &url, const Str &dest, Json *immutable = nullptr);   // returns the headers
Str unpackArchive(const Str &file, const Str &dir, int64_t *lastModified);

struct LockNode;
struct LockEdge {
  std::shared_ptr<LockNode> node;   // or null: follows
  Strs follows;
};
struct LockNode {
  Input locked, original;
  bool flake = true;
  std::optional<Strs> parent;   // for a relative path input: the input that it is relative to
  std::map<Str, LockEdge> inputs;
};
struct LockFile {
  std::shared_ptr<LockNode> root = std::make_shared<LockNode>();
  static LockFile parse(const Str &text);
  Json toJson() const;
  Str text() const { return toJson().dump(2) + "\n"; }
};
struct FlakeInput {
  std::optional<Input> ref;
  bool flake = true;
  std::optional<Strs> follows;
  std::map<Str, FlakeInput> overrides;
};
struct Flake {
  Input original;
  Fetched src;
  Str dir, description;
  std::map<Str, FlakeInput> inputs;
  Value *config = nullptr;
  Str root() const { return src.path + (dir.empty() ? "" : "/" + dir); }
};
struct LockFlags {
  bool update = true, write = true, recreate = false, commit = false;
  std::set<Strs> updates;
  std::map<Strs, Input> overrides;
};
struct LockedFlake {
  Flake flake;
  LockFile lock;
};
LockedFlake lockFlake(const Input &ref, const LockFlags &f);
void callFlake(const LockedFlake &f, Value &out);
