class MethodSet
  def class_eval(*a, &b) = [:ms_class_eval, a, b.call]
  def module_eval(*a, &b) = [:ms_module_eval, b.call]
  def class_exec(*a, &b) = [:ms_class_exec, a, b.call]
  def module_exec(*a, &b) = [:ms_module_exec, b.call]
  def instance_exec(*a, &b) = [:ms_instance_exec, a, b.call]
  def instance_eval(*a, &b) = [:ms_instance_eval, b.call]
end
class Host
  def self.hook(base)
    base.class_eval do
      def hooked = :hooked
    end
    base.module_eval { def hooked2 = :hooked2 }
    base.class_exec(5) { |n| define_method(:five) { n } }
    base.module_exec { def six = 6 }
  end
end
class Tgt; end
class SelfUser
  class_eval { def blk_def = :blk_def }
  class_exec(1) { |n| define_method(:ex) { n } }
end
class Tgt2; end
Host.hook(Tgt)
blk = proc { def seven = 7 }
Tgt2.class_eval(&blk)
Tgt2.instance_exec(3) { |x| @iv = x }
Tgt2.instance_eval { @jv = 4 }
ms = MethodSet.new
t = Tgt.new
[t.hooked, t.hooked2, t.five, t.six, Tgt2.new.seven, Tgt2.instance_variable_get(:@iv), Tgt2.instance_variable_get(:@jv),
 ms.class_eval(1) { :a }, ms.module_eval { :b }, ms.class_exec(2) { :c }, ms.module_exec { :d },
 ms.instance_exec(9) { :e }, ms.instance_eval { :f },
 SelfUser.new.blk_def, SelfUser.new.ex, Tgt.class_eval { self }, Tgt.instance_eval { self }]
