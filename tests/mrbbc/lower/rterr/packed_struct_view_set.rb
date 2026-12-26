# PACKED_STRUCT: a view over a String's bytes is frozen, so a write raises before the value is looked at.
K = Struct.packed(a: :u32)
K.view("abcd".freeze).a = "x"
