# a computed send of a name only an interpolated define_method makes finds that method
class K
  %w[red].each { |c| define_method("#{c}?") { true } }
end

K.new.send(("re" + "d?").to_sym)
