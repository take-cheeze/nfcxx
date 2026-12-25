# respond_to?(name, true) of Module's private methods, and a method wrapped by define_method and ruby2_keywords (rack-mini-profiler)
class Tp; end
module Mq; end
k = [Tp, Mq, String, Class, Comparable]
%i[ruby2_keywords define_method alias_method attr_accessor remove_method module_function include extend private prepend attr attr_reader attr_writer public protected undef_method remove_const private_constant public_constant deprecate_constant const_missing included inherited extended prepended method_added define_singleton_method allocate new superclass instance_method private_class_method].each do |m|
  p [m, k.map { |c| [c.respond_to?(m), c.respond_to?(m, true)] }]
end
p Tp.respond_to?(:ruby2_keywords, true), Tp.respond_to?(:ruby2_keywords), Object.new.respond_to?(:ruby2_keywords, true)
module Prof
  class << self
    attr_accessor :current
    def clean_method_name(m) = m.to_s
    def profile_method(klass, method, type = :profile, &blk)
      clean = clean_method_name(method)
      with_profiling    = ("#{clean}_with_mini_profiler").intern
      without_profiling = ("#{clean}_without_mini_profiler").intern
      return if klass.send :method_defined?, with_profiling
      klass.send :alias_method, without_profiling, method
      klass.send :define_method, with_profiling do |*args, &orig|
        return self.send without_profiling, *args, &orig unless Prof.current
        begin
          self.send without_profiling, *args, &orig
        ensure
          Prof.current = nil
        end
      end
      if klass.respond_to?(:ruby2_keywords, true)
        klass.send(:ruby2_keywords, with_profiling)
      end
      klass.send :alias_method, method, with_profiling
    end
  end
end
class Tpl
  def render(view, locals, buffer = nil, implicit_locals: [], add_to_stack: true, &block)
    [view, locals, buffer, implicit_locals, add_to_stack, block && block.call(:x)]
  end
end
Prof.profile_method(Tpl, :render) { |x, y| "R" }
def part(t, v, l, block)
  t.render(v, l, add_to_stack: !block) { |*name| [name, block] }
end
2.times do
  p part(Tpl.new, 1, { a: 1 }, nil), part(Tpl.new, 1, {}, 3), Tpl.new.render(1, {}), Tpl.new.render(1, { b: 1 }) { 3 }
  p Tpl.new.render(1, {}, implicit_locals: [2]), Tpl.new.render(1, {}, "buf")
  Prof.current = 1
end
