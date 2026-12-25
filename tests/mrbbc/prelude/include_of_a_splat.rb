# include(*modules), extend(*modules) and prepend(*modules) of a class body or a class_eval's block, in a program that has methods of those names
# elsewhere (Rails' UrlFor: `include(*_url_for_modules)`)
class Doc
  def include(*names) = [:mine, names]
  def extend(*names) = [:mine_too, names]
  def prepend(*names) = [:front, names]
  def all = [include(*%w[a b]), extend(*[1]), prepend(*[])]
end

module One; def one = 1; end
module Two; def two = 2; end
module Front; def one = "front #{super}"; end
module Mods
  def mods = [One, Two]
end

p Doc.new.all
body = proc { include(*mods) if respond_to?(:mods) }
named = Class.new { extend Mods }
named.class_eval(&body)
p named.new.one, named.new.two
class Base
  extend(*[Mods, One])
  include(*mods)
  prepend(*[Front])
end
p Base.new.one, Base.new.two, Base.one
m = Module.new do
  extend Mods
  include(*mods)
end
p m.include?(One), m.include?(Two), m.include?(Front)
