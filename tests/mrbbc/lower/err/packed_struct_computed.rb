# PACKED_STRUCT: the members and types of Struct.packed must be literal at the call (the accessors and the byte layout are
# made from them at build time); a computed Hash of them is refused.
h = {a: :u32}
K = Struct.packed(**h)
K
