// Profiles (docs/notes/nix.md, "Profiles"): the generations of "nix profile", nix-env, nix-channel and of the --profile of others.
// PATH is a link to PATH-N-link, the current generation, and that one links to a store path.
#pragma once
#include "store.hpp"

inline const Str profilesDir = "/nix/var/nix/profiles";
inline const Str channelsProfile = profilesDir + "/channels";

struct Generation {
  int number;
  Str link;
  time_t time;
};
void addToProfile(const Str &at, const Str &storePath);   // Profile(AT).add(), and nobody else does at the same time
struct Profile {
  Str path;
  explicit Profile(const Str &at = "");   // "": the one that is in use for the commands without --profile
  int current() const;                    // 0: none
  std::vector<Generation> generations() const;   // the oldest first
  Str target() const;                     // the current generation's store path, or ""
  void add(const Str &storePath);         // as a new generation, unless the last one is the same, and switches to it
  void list() const;
  void rollback(std::optional<int> to, bool dryRun = false);   // without TO to the one before
  void remove(const Strs &spec, bool dryRun);   // numbers, "old", "+N" (keep N) or "Nd" (what was replaced more than N days ago)
  Str commandsDir() const;                // where the scripts for its programs are
  void writeCommands() const;             // those scripts: the programs name /nix/store, which only the namespace has
  void adviseCommands() const;            // says where they are, when they are not on the PATH
private:
  void removeSome(const std::function<bool(const Generation &)> &which, bool dryRun, bool newestFirst = false);
  void switchTo(int number);
};
void useProfile(const Str &path);            // for the commands without --profile
std::vector<Profile> allProfiles();          // those that the store knows
Str followToStore(Str path);                 // the store path that PATH, maybe through several links, leads to; "" when it does not
