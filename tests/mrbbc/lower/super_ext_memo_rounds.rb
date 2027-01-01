# A super in a module that an object extends is answered once per object's extensions and method epoch (super_def_cached):
# the same object asked again, another object that extends the same modules in another order, a clone, a later extend of
# the same object, a singleton method added later and a method defined later in the class all get their own answers.
class SeLog
  def level = 1
  def call(x) = "base#{x}"
  def respond_to?(n, all = false) = n == :zzz || super
end
module SeTag
  def level = super + 10
  def call(x) = "tag(" + super + ")"
  def respond_to?(n, all = false) = n == :tag || super
end
module SeSafe
  def level = super * 2
  def call(x) = "safe[" + super(x + 1) + "]"
end
module SeLate
  def level = super + 100
end
out = []
a = SeLog.new.extend(SeTag)
b = SeLog.new.extend(SeTag).extend(SeSafe)
c = SeLog.new.extend(SeSafe).extend(SeTag)
plain = SeLog.new
4.times do |round|
  [a, b, c, plain].each do |o|
    out << o.level << o.call(round) << o.respond_to?(:tag) << o.respond_to?(:zzz) << o.respond_to?(:level) << o.respond_to?(:nope)
  end
  d = b.clone
  out << d.level << d.call(round)
  case round
  when 0
    a.extend(SeLate)
  when 1
    def c.level = super + 1000
    d.extend(SeLate)
    out << d.level << b.level
  when 2
    class SeLog
      def level = 5
    end
  end
end
out.inspect
