mrbbc's mrbgem layers are now static data. The lowering writes the removed gems' classes, and the program's symbols they
define with their tokens, as sorted constant tables. The program passes them to the runtime in one call
(`mrbbc_gem_tables`), and the runtime searches them by binary search. This replaces a registration call per name at
start (`mrbbc_gem_hide_const`, `mrbbc_gem_layer`) that grew a list searched linearly. nfcast-rb now takes a `(null TYPE)`
operand.
