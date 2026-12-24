# a computed send of a name only an interpolated define_method makes finds it (computed_def); its program has no type facts
class K
  %w[red].each { |c| define_method("#{c}?") { true } }
end

K.new.send(("re" + "d?").to_sym)
