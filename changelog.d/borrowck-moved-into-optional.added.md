- C++ borrow checker: a container moved into a `std::optional` by its constructor or assignment keeps its elements there, so a
  pointer to one is reported when used after the optional ended.
