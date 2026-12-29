# its own def of a column's name: the link's prediction is wrong for it, and the lookup's answer is what runs
class Draft < Base
  def title = "draft " + super
  def summary = [id, title, rank]
end
