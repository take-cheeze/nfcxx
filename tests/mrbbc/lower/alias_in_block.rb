# alias in a stored block run with class_eval (ActiveSupport::Concern's prepended, a class_eval of a class another library
# defines): it aliases on the block's self, as its defs do.
module Hook
  def self.prepended_block(&b) = @blk = b
  def self.apply(base) = base.class_eval(&@blk)
  prepended_block do
    def shout = "yes"
    alias include_a? shout
    alias include_b? base_name
    alias orig_name base_name
    def base_name = "new #{orig_name}"
  end
end
class Post
  def base_name = "post"
end
Hook.apply(Post)
[1].each { alias top_alias puts }
result = [Post.new.include_a?, Post.new.include_b?, Post.new.base_name, Post.new.orig_name,
          Object.new.respond_to?(:include_a?)]
result
