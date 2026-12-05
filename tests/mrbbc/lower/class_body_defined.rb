# defined?(Const) in a class body and in a method: a constant read under a catch (the pinned mruby's parser has no
# defined? of a constant, so class_body_defined.want is CRuby's value).
module Ver
  STRING = "1.2" unless defined?(::Ver::STRING)
  STRING2 = "3.4" unless defined?(STRING2)
  NOPE = defined?(::Ver::Missing::Deeper)
  def self.check; [defined?(STRING), defined?(Nothing)]; end
end
[Ver::STRING, Ver::STRING2, Ver::NOPE, Ver.check]
