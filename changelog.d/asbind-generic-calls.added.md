- nfcasbind (`lib/asbind`): the generic calling convention. With `NFCASBIND_GENERIC` or `AS_MAX_PORTABILITY` defined,
  every registration goes through `asCALL_GENERIC` wrappers, for targets without AngelScript's native calls;
  `NFCASBIND_FN` gives one's own registrations the same. `scripts/setup-angelscript.sh` also builds
  `libangelscript-portable.a`, and `tests/angelscript/run.sh` runs every program against it too.
