# UM_PLAIN and ATTR_LINK: attribute methods compiled once into a shared module and given to each model by define_method of their
# UnboundMethod (ActiveSupport::CodeGenerator's way). The entry has the def's own number, and a self call of an attribute the
# link (attr_link.link) gives the class is called direct when the lookup finds that def. Each way a prediction is wrong is here:
# the model's own def (also one that runs later), a prepended module, another module's method of the name, a redefinition, a
# removal, and a class the link names that never got the methods.
CACHE = Module.new
CACHE.module_eval do
  def title; _read_attribute("title"); end
  def title=(value); _write_attribute("title", value); end
  def body; _read_attribute("body"); end
  def rank; _read_attribute("rank"); end
  def pair(a, b = 2) = [a, b]
  def chain; ["cache", super]; end
end
# not the shared module: a def of an attribute's name that reads nothing (the link's reader mark tells them apart)
OTHER = Module.new
OTHER.module_eval do
  def body = "other body"
end

module Attributes
  def _read_attribute(name) = @attrs[name]
  def _write_attribute(name, value) = (@attrs[name] = value)
  def chain = "attributes"
  def initialize = (@attrs = { "title" => "t", "body" => "b", "rank" => 3 })
end

def model(cls, names, from = CACHE)
  generated = Module.new
  cls.include(generated)
  names.each { |as, name| generated.define_method(as, from.instance_method(name)) }
  generated
end
ALL = { title: :title, "title=": :"title=", body: :body, rank: :rank, pair: :pair, chain: :chain, heading: :title }

class Post
  include Attributes
  def summary = [title, body, rank, heading, [1].map { title }]
  def retitle(value) = (self.title = value; title)
  def pairs = [pair(1), pair(1, 3)]
  def chained = chain
end
POST_GEN = model(Post, ALL)

# the model's own def wins
class Draft
  include Attributes
  def title; "draft " + super; end
  def summary = [title, body, rank]
end
model(Draft, ALL)

# a prepended module is found first
module Loud
  def title = super.upcase
end
class Note
  include Attributes
  prepend Loud
  def summary = [title, body, rank]
end
model(Note, ALL)

# another module's methods of the names: one included in front of the generated module, one defined from another module
module Titled
  def title = "titled"
end
class Memo
  include Attributes
  def summary = [title, body, rank]
end
model(Memo, { title: :title, rank: :rank })
model(Memo, { body: :body }, OTHER)
Memo.include(Titled)

# in the link, with no attribute method at all
class Bare
  def title = "bare"
  def rank = 0
  def summary = [title, rank, (begin; body; rescue NameError; "no body"; end)]
end

# (a method_missing in the program: its self calls are lowered as lookups that VERIFIED_DIRECT checks)
class Ghost
  def method_missing(name, *) = "ghost #{name}"
  def respond_to_missing?(*) = true
end

out = []
post = Post.new
out << post.summary << post.retitle("T2") << post.pairs << post.chained
out << Draft.new.summary << Note.new.summary << Memo.new.summary << Bare.new.summary
# the generated methods as Ruby sees them
um = Post.instance_method(:heading)
out << [um.owner == POST_GEN, um.name, um.arity, Post.instance_method(:pair).arity, POST_GEN.instance_methods(false).sort]
out << (begin; post.pair; rescue ArgumentError => e; e.message; end)
out << um.bind(Draft.new).call << Ghost.new.title
# a later redefinition, a removal and a change of visibility
POST_GEN.define_method(:rank) { 99 }
out << post.summary
POST_GEN.send(:remove_method, :body)
out << (begin; post.summary; rescue NameError => e; e.is_a?(NameError); end)
POST_GEN.send(:private, :heading)
out << (begin; post.heading; rescue NoMethodError => e; e.class; end)
# a def of the model's own that runs later: until then the generated method answers
class Late
  include Attributes
  def summary = [title, rank]
end
model(Late, ALL)
late = Late.new
out << late.summary
class Late
  def title = "own title"
end
out << late.summary
out
