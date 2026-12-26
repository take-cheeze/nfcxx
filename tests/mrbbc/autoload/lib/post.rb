class Post
  AUTHOR = User.who
  def title = "post by #{AUTHOR}"
end
