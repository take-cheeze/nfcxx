- C++ borrow checker: a container moved into a `std::optional`, or pushed into a local vector of containers, keeps its elements
  there, so a pointer to one is reported when used after the new owner ended, was cleared or (the `optional`) was reset.
