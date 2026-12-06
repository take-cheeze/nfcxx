- nfcasbind (`lib/asbind`): `bind_namespace` binds nested namespaces into script namespaces of their names (types of
  other namespaces qualified in full in each declaration), and classes with virtual bases (the base's fields as property
  accessors, its methods and `add_ref`/`release` through wrappers, handle casts to and from a virtual base)
  (`tests/angelscript/spaces.cpp`, docs/notes/reflection.md).
