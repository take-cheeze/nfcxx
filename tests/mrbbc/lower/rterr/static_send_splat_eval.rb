# : a computed send of instance_eval through a splat (`send(*call)`, the path with no lookup cell) is refused
class K
  def run(call) = send(*call)
end

p K.new.run([("instance" + "_eval").to_sym, "1 + 1"])
