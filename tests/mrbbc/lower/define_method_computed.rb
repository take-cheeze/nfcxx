# define_method and alias_method of a computed name with no def of that name: the plain and the by-name calls find it (keep_runtime_names)
class B
  %w[a b].each { |n| define_method("get_#{n}") { n * 2 } }
  define_method("sum_" + "x") { |x, y = 2| x + y }
  def foo = 5
  %w[x y].each { |n| alias_method("tt_#{n}", :foo) }
  %w[p q].each { |n| define_singleton_method("ss_#{n}") { |a| [n, a] } }
end
def t; yield; rescue NoMethodError, ArgumentError => e; [e.class, e.message[0, 16]]; end
b = B.new
[b.get_a, b.get_b, b.sum_x(1), b.respond_to?(:get_a), b.respond_to?("get_" + "z"), b.send("get_" + "a"), b.public_send(:get_b),
 B.instance_methods(false).sort, b.tt_x, b.tt_y, B.ss_p(1), B.ss_q(2), B.send("ss_" + "p", 3), t { b.sum_x }, t { b.get_c }]
