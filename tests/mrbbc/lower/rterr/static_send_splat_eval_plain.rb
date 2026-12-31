# : the same refusal in a program lowered without the send guard (--no-send-guard): the splat path checks the name itself
class K
  def run(call) = send(*call)
end

p K.new.run([("instance" + "_eval").to_sym, "1 + 1"])
