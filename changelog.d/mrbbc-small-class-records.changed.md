mrbbc: a class record keeps only what every class has (52 bytes on a 32-bit target, a 64-byte pool cell instead of 112);
the singleton constants, Struct and Data members and the include, extend and prepend lists move to a record made the
first time a class has one of them.
