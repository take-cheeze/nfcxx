# PACKED_STRUCT: a record of an array is replaced by an instance of its class only, not by one of the same layout.
K = Struct.packed(a: :u32)
L = Struct.packed(a: :u32)
K.array(1)[0] = L.new(1)
