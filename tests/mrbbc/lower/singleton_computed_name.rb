# define_singleton_method and singleton_class.define_method of a computed name on an Object
o = Object.new
%w[a b].each { |n| o.define_singleton_method("get_#{n}") { n } }
u = Object.new
%w[c d].each { |n| u.singleton_class.define_method("get_#{n}") { |x = 1| [n, x] } }
missing = begin
  o.get_c
rescue NoMethodError => e
  e.class
end
[o.get_a, o.get_b, o.respond_to?(:get_a), u.get_c, u.get_d(2), missing]
