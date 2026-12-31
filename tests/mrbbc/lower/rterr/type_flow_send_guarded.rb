# COMPUTED_SEND_GUARD: the type flow of a program with a computed send has @v an Integer, as no store the lowering sees gives
# it anything else: a computed send of instance_variable_set is refused when it runs
class Box
  def initialize = @v = 1
  def v = @v
  def call(name, *args) = send(name, *args)
end
b = Box.new
b.call([:v, :instance_variable_set][b.v], :@v, "s")
b.v + 1
