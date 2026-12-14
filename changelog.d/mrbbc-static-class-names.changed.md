mrbbc: a class or module defined in a class body takes its full name (`A::B`) from the lowered program's static data
(`mrbbc_class_in`, `mrbbc_module_in`) when the outer class's name makes it, instead of a heap copy per class.
