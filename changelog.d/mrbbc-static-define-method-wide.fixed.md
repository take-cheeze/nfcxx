mrbbc: a `define_method` with a literal name and block in a class body (the static define_method) kept only the low 14 bits
of its method number in its def row, so in a program with more than 16,384 methods a call of it ran another method (seen in
the pinned Discourse world: `obj.dm(1)` ran an association reader). The lowering now defines such a method as a def in a
class body is defined when its number does not fit a row.
