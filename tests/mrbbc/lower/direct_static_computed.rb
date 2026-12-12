# A send of a computed name reaches the method; the self call beside it is still bound to the one definition.
class DirectComputed
  def k
    7
  end

  def t(n)
    send(n) + 1
  end

  def u
    k + 1
  end
end

obj = DirectComputed.new
[obj.t(:k), obj.u]
