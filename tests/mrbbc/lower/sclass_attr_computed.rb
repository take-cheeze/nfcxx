# a computed attr_reader name in a `class << self` body: an accessor of the singleton class.
class Cfg
  class << self
    attr_reader "a".to_sym
  end
  @a = 5
end
result = [Cfg.a, Cfg.respond_to?(:a), Cfg.new.respond_to?(:a)]
result
