# Kernel#binding as a value: what a program passes on to eval (i18n's load_rb), and its receiver
class Loader
  def load_rb(source) = [eval(source, binding, "file.rb"), false]
  def here = binding
end
begin
  Loader.new.load_rb("1 + 1")
rescue NotImplementedError
  nil # (no compiled unit of the string)
end
loader = Loader.new
p loader.here.receiver.equal?(loader), loader.here.class, binding.receiver, TOPLEVEL_BINDING.receiver
