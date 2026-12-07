- nfcasbind (`lib/asbind`): C++ function templates and member function templates. The specializations a variable of type
  `nfcasbind::instances` in the template's namespace or class lists (`inline constexpr nfcasbind::instances
  twice_of{^^twice<int>, ^^twice<std::string>};`, `static constexpr nfcasbind::instances get_of{^^get<int>};`) are each
  registered as a function, method, static member function or operator of its own, named as the template (overloads by
  parameter types) or by the variable's `[[=nfcasbind::rename]]`, natively and through the generic calling convention, with
  converted parameters, funcdefs and default-argument overloads; a class template's list applies to each instance.
  `bind_namespace` and class members no longer take in the function template specializations EDG's `members_of` lists
  (a specialization the program happened to instantiate was registered), nor templates (an operator function template's
  reflection broke the gcc backend's build) (`tests/angelscript/fntemplates.cpp`).
