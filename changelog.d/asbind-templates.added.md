- nfcasbind (`lib/asbind`): C++ class templates as AngelScript template types. A class template annotated
  `[[=nfcasbind::script_template]]` is registered as a script template (`Stack<class T>`, `asOBJ_TEMPLATE`), and each
  instance a type alias of its namespace names (`using IntStack = Stack<int>;`) as an explicit template specialization
  (`Stack<int>`, `Stack<string>`, `Stack<Vec2>`) with the instance's members and kind (value or reference: the template's
  annotations apply to each instance), natively and through the generic calling convention; declarations name instances
  as parameters, results, data members, funcdef parameters and array elements, and the template callback refuses a subtype
  with no C++ instance (`Stack<double>` does not build). `bind_namespace` no longer expands type aliases and class template
  specializations (EDG's `members_of` lists both, and mangles an alias's reflection as its type's)
  (`tests/angelscript/templates.cpp`).
