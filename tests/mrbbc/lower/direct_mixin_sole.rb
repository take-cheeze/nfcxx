# MIXIN_ONLY (sole_self_target): prepend, extend and a block class_eval leave a self call of kept and near bound direct, each
# having one def in the program. The other names break that in a way the dynamic lookup has to find: a second def brought by
# a mixin, by a block, or a def made only in a block, and a builtin module's method of the name.
module Loud
  def voice = "LOUD"
end
module Quiet
  def hush = "quiet"
end

class Base
  def kept = "kept"
  def near = "near"
  def voice = "soft"
  def shade = "base-shade"
  def mood = "base-mood"
  def tone = "base-tone"
  def between?(a, b) = "own between"
  def run = [kept, near, voice, shade, mood, tone, between?(1, 2)]
  def probe = (only_evaled rescue "none")
end

class Prepended < Base; end
Prepended.prepend(Loud)

class Evaled < Base; end
Evaled.class_eval do
  def shade = "evaled-shade"
  def only_evaled = "evaled"
end

module Between
  def self.make = Module.new do
    def mood = "anonymous-mood"
  end
end
class Anon < Base; end
Anon.prepend(Between.make)

class Cmp < Base; end
Cmp.prepend(Comparable)

one = Base.new
one.extend(Loud)
two = Base.new
two.extend(Quiet)
three = Base.new
three.instance_eval do
  def tone = "own-tone"
end

[Base.new.run, Prepended.new.run, Evaled.new.run, Anon.new.run, Cmp.new.near, one.run, two.run, two.hush, three.run, Base.new.probe, Evaled.new.probe]
