# a computed send of a name only an interpolated define_method makes is refused (the name is not a static literal)
class K
  %w[red].each { |c| define_method("#{c}?") { true } }
end

K.new.send(("re" + "d?").to_sym)
