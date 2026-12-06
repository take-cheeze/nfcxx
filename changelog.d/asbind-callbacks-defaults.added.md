- nfcasbind (`lib/asbind`): a `std::function<R(A...)>` parameter is a funcdef the script passes a function or lambda to
  (the C++ side gets a `std::function` that runs it, kept or called at once), and a parameter with a default argument
  gives an overload without it (functions, methods, static member functions, constructors, factories);
  `tests/angelscript/calls.cpp`.
