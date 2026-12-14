# : a computed send of instance_eval with a block is refused
class K
end

K.new.send(("instance" + "_eval").to_sym) { 1 }
