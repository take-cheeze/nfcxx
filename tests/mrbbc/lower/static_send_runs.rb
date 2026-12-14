# : a computed send of a static, non-rebinding name runs (the program's :greet, a builtin's :size)
class K
  def greet(x)
    "hi #{x}"
  end
end

k = K.new
n = ("gr" + "eet").to_sym
"#{k.send(n, "a")}|#{k.public_send(n, "b")}|#{[1, 2].send(("si" + "ze").to_sym)}"
