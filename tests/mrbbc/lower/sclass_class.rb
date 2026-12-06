# A class and a module opened in the `class << self` body of a module and of a class (translate_accelerator.rb's
# MissingTranslation in I18n's): constants of the singleton class, named as CRuby 4.0 names them ("#<Class:0x...>::Name", the
# address normalized here), read from the methods defined in that body, from their blocks, from the class's own body and
# methods, and not from the module's other methods (a NameError) or as a plain name elsewhere. Reopened when the body runs again.
module I18n
  class << self
    class MissingTranslation
      LEVEL = 2
      def hi = [:hi, LEVEL, LIMIT]
      def self.k = [self].first.name
      class Detail
        def up = [LEVEL, LIMIT, Mod::X]
      end
      def detail = Detail
    end
    module Mod
      X = 3
      def self.x = X
    end
    LIMIT = 4
    def miss = MissingTranslation
    def mod_x = [Mod::X, Mod.x]
    def blk = [1].map { MissingTranslation }.first
    def translate(v) = v == :missing ? MissingTranslation : v
  end
  def self.outer
    MissingTranslation
  rescue NameError => e
    e.class
  end
end

class Foo
  class << self
    class Bar < StandardError
    end
    def bar = Bar
    def fail = raise(Bar, "bar!")
  end
  class << self
    class Bar
      TAG = :reopened
    end
    def tag = [Bar::TAG, Bar.equal?(bar)]
  end
end

def plain
  MissingTranslation
rescue NameError => e
  e.class
end

norm = ->(s) { s.sub(/0x\h+/, "0xX") }
m = I18n.miss
r = [norm.(m.name), norm.(m.inspect), norm.(m.to_s), norm.(m.k), m.new.hi, I18n.mod_x, I18n.blk.equal?(m), I18n.outer, plain]
r << norm.(m.new.detail.name) << m.new.detail.new.up
r << (I18n.translate(:missing) == m) << (I18n.translate(:x) != m)
r << norm.(Foo.bar.name) << (Foo.bar.superclass == StandardError) << Foo.tag
r << (begin; Foo.fail; rescue Foo.bar => e; [norm.(e.class.name), e.message]; end)
r << (norm.(I18n.miss.name) == norm.(Foo.bar.name).sub("Bar", "MissingTranslation"))
r
