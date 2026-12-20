# the call of a Method of a builtin method is refused, not guessed
Integer.public_instance_method(:to_f).bind_call(3)
