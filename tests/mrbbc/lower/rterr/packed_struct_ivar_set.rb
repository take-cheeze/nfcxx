# PACKED_STRUCT: a member is no instance variable; one of its name cannot be made beside it by reflection.
K = Struct.packed(a: :u32)
K.new(1).instance_variable_set(:@a, 2)
