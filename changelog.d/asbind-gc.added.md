- nfcasbind (`lib/asbind`): garbage collected types. A class annotated `[[=nfcasbind::gc]]` is `asOBJ_GC`, with the
  collector's behaviours from its counting functions (or the `nfcasbind::gc_counted` base) and the references it holds
  found by reflection (pointers to counted types and vectors of them); its factories register new objects with the
  collector (`tests/angelscript/cycles.cpp`).
