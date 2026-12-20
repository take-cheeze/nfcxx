# shims: 2
# untyped proven receiver: Vec.new is an instance of the program's class Vec, so dot and len bind to Vec's natives (the
# table's rows, gen_names.rb --table) and each is a direct call of its nfcx_shim_<symbol>
class Vec
end
Vec.new.dot(3) + Vec.new.len
