# attr_* by a name made at run time: the program's top level tells the runtime of the two bodies (mrbbc_dyn_attr_ids),
# a call that the C emitter writes too, so the runtime's header has to declare it
class Box
  %w[reader writer].each { |kind| public_send("attr_#{kind}", :v) }
end
b = Box.new
b.v = 5
[b.v + 1, b.respond_to?(:v=)]
