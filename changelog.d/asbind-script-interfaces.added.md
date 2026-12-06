- nfcasbind (`lib/asbind`): script classes implementing C++ interfaces. A class annotated
  `[[=nfcasbind::script_interface]]` is a script interface (`RegisterInterface`) whose methods are its pure virtual
  functions; with a proxy deriving from `nfcasbind::script_proxy<T>` (each override one `call<^^T::f>(args...)`), host
  functions taking `T *`, `T &`, `std::shared_ptr<T>` or `std::unique_ptr<T>` accept script objects and call them
  through the interface, the smart pointers keeping them (`tests/angelscript/behaviors.cpp`).
