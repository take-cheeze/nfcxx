# PACKED_STRUCT: a view needs a String whose bytes cannot change under it: a frozen one.
K = Struct.packed(a: :u32)
s = +"abcd"
s << "e"
K.view(s)
