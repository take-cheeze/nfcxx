# The text of a Method and an UnboundMethod, Module's calls with no names, and the defaults of the main Thread
def show(n); print n, ": "; begin; r = yield; p r; rescue NoMethodError, NotImplementedError, ArgumentError, TypeError, RangeError, StopIteration => e; puts "#{e.class}: #{e.message}"; end; end
class Pq; def self.sa(x) = x; def go(a, b = 1, *c, d:, e: 2, **f, &g) = 1; end
show(1) { [5.method(:+), 5.method(:+).unbind, 5.method(:+).unbind.bind(3), "a".method(:sub).to_s, [].method(:push).inspect] }
show(2) { [5.method(:+).original_name, 5.method(:+).unbind.original_name, Integer.instance_method(:+), Integer.instance_method(:+).owner] }
show(3) { [Pq.new.method(:go).inspect.sub(/ \S+:\d+>/, ">"), Pq.method(:sa).inspect.sub(/ \S+:\d+>/, ">"), Pq.instance_method(:go).inspect.sub(/ \S+:\d+>/, ">")] }
show(4) { [Comparable.attr, Comparable.attr_reader, Comparable.attr_writer, Comparable.attr_accessor, Comparable.private_constant, Comparable.public_constant, Comparable.private_class_method, Comparable.deprecate_constant] }
show(5) { h = {a: 1}; [h.transform_keys!, h.transform_keys!(&:to_s), h.transform_keys!({"a" => 2}), h] }
show(6) { [GC.latest_compact_info, GC.config, Process.maxgroups, Kernel.block_given?] }
show(7) { [Fiber.set_scheduler(nil)] }
show(8) { t = Thread.current; [t.keys, t.priority, t.report_on_exception, t.abort_on_exception] }
show(9) { t = Thread.new { Thread.current[:a] = 1; Thread.current.keys }; t.value }
show(10) { o = Object.new; def o.hi(...) = 1; o.method(:hi).inspect.sub(/ \S+:\d+>/, ">").sub(/0x\h+/, "") }
