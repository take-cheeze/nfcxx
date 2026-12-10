# fast_blank's String#blank? and blank_as? (the gem's C extension, unmodified), under CRuby and lowered
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

['', ' ', "\t\n\v\f\r ", 'a', ' a ', "　", " ", "  x", "\0", "\u0085"].each_with_index do |s, i|
  show("#{i} (#{s.bytesize} bytes)") { [s.blank?, s.blank_as?] }
end
show('binary') { "\xff ".b.blank? }
