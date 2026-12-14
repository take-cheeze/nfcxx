- **mrbbc instance variables are slots of a class layout**: an object keeps one value per instance variable in slots its
  class's layout names (learned from its instances), plus a list for the rest, instead of a node of name, value, link and
  symbol per variable. The order the variables were set in is kept (an object that sets them out of its layout's order
  moves to its list). On the Wio Terminal build (value 4) the map scene's objects and their variables shrink from 90 KB
  to 26 KB. `MRBBC_IVAR_FLT` (on by default on a hosted target) keeps room for an unboxed Float per variable; without it
  a variable is one value and `mrbbc_setiv_flt` boxes.
