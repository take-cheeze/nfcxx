Post.attributes(:id, :title, :"title=", :body, :rank)
Draft.attributes(:id, :title, :rank)
ExtraNote.attributes(:title)
post = Post.new
p post.summary, post.retitle("T2"), Draft.new.summary, ExtraNote.new.summary, Ghost.new.title
# a redefinition after the program started
class Post
  def rank = 99
end
p post.summary
