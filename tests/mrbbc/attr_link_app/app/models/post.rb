class Post < Base
  def summary = [id, title, body, rank]
  def retitle(value) = (self.title = value; title)
end
