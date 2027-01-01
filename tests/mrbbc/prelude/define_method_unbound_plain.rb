# define_method of an UnboundMethod of a def (UM_PLAIN: the new name gets the def's own method, as ActiveSupport::CodeGenerator's
# shared attribute methods are given to each model): the method is the new owner's (owner, name, arity, visibility, method_added,
# where a super goes on), and the bodies the runtime keeps on the define_method path (a class's method, which binds
# to its own instances only; a module that is an ancestor already; a Method of an object) answer as before.
CACHE = Module.new
CACHE.module_eval do
  def title; read("title"); end
  def title=(v); write("title", v); end
  def opt(a, b = 2, *r) = [a, b, r]
  def up; [:cache_up, super]; end
  def kw(a, k: 1) = [a, k]
  def blk; yield 2; end
end
module Base
  def read(n) = @h[n]
  def write(n, v) = (@h[n] = v)
  def up = :base_up
end
class Post
  include Base
  GEN = Module.new
  include GEN
  def initialize; @h = { "title" => "t" }; end
  def shout; title.upcase + heading; end
  def set(v); self.title = v; title; end
end
names = { title: :title, "title=": :"title=", heading: :title, opt: :opt, up: :up, kw: :kw, blk: :blk }
added = []
Post::GEN.singleton_class.send(:define_method, :method_added) { |n| added << n }
names.each { |as, name| Post::GEN.define_method(as, CACHE.instance_method(name)) }
p added
post = Post.new
p post.shout, post.set("x"), post.heading
p post.opt(1), post.opt(1, 3, 4), post.kw(1), post.kw(1, k: 2), post.blk { |x| x * 3 }
p post.up
m = Post.instance_method(:heading)
p m.owner == Post::GEN, m.name, m.arity
p post.method(:opt).arity, post.method(:title).owner == Post::GEN, post.method(:heading).unbind.bind(post).call
p Post::GEN.instance_methods(false).sort
p post.respond_to?(:heading), Post.public_method_defined?(:heading), post.public_send(:heading), post.send(:opt, 5)
begin; post.opt; rescue ArgumentError => e; p e.message; end
# the entry is a method of its own: the shared def redefined later does not change it, and it is redefined, hidden and removed alone
CACHE.module_eval { def title; "new shared"; end }
p post.heading
class Post; def title = "own"; end
p post.shout
Post::GEN.send(:private, :heading)
begin; post.heading; rescue NoMethodError => e; p e.class; end
p post.shout
Post::GEN.send(:remove_method, :opt)
p post.respond_to?(:opt), CACHE.instance_methods(false).include?(:opt)
# given on to a second owner from the first
class Page
  include Base
  def initialize; @h = { "title" => "page" }; end
end
Page.define_method(:name2, Post::GEN.instance_method(:title))
p Page.new.name2, Page.instance_method(:name2).owner
# a class's method, on a subclass
class Animal
  def speak = "#{self.class} speaks"
end
class Dog < Animal; end
Dog.define_method(:bark, Animal.instance_method(:speak))
p Dog.new.bark
# a module the owner includes already, and a Method of an object
module Greet
  def hi = "hi from #{self.class}"
  def up; [:greet_up, super]; end
end
class Host
  include Base
  include Greet
end
Host.define_method(:hello, Greet.instance_method(:hi))
Host.define_method(:up2, Greet.instance_method(:hi))
p Host.new.hello, Host.new.up2, Host.instance_method(:hello).owner
Host.define_method(:hi3, Host.new.method(:hi))
p Host.new.hi3
# the entry given on once more keeps its super in the newest owner
class Site
  include Base
end
Site.define_method(:up3, Post::GEN.instance_method(:up))
p Site.new.up3, Site.instance_method(:up3).owner
