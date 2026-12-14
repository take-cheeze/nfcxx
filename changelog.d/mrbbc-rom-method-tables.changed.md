mrbbc: a native gem's static method table (`MRB_MT_INIT_ROM`, every key a presym) stays in the gem's ROM: its rows are one
run on the class's method list (`mrbbc_def_rows`) and one entry of the native registry, instead of a heap method record
and a registry entry per row. A row costs RAM again only when something redefines, aliases or removes it.
