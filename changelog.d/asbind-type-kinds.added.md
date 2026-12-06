- nfcasbind (`lib/asbind`): more kinds of reference types. A class annotated `[[=nfcasbind::scoped]]` is a scoped
  reference type (`asOBJ_SCOPED`: factories, deleted by the script at the end of its scope, no handles; by-value
  parameters and results through wrappers, `const T &in`/`T &out` references, `opAssign`), one annotated
  `[[=nfcasbind::nohandle]]` a reference type without handles (`asOBJ_NOHANDLE`, host objects as global properties); a
  counted type with a `weakref_flag()` member (the new `nfcasbind::weakref_counted` base, and `gc_counted`) takes the
  weakref add-on's `weakref<T>` and `const_weakref<T>` (`asBEHAVE_GET_WEAKREF_FLAG`). `scripts/setup-angelscript.sh`
  builds the `weakref` add-on (`tests/angelscript/kinds.cpp`).
