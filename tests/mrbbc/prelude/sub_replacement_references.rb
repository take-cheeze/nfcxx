# \&, \`, \' and \k<name> in the replacement of sub and gsub
puts "a'b\\c".gsub(/['\\]/, '\\\\\&')
puts "a'b".sub(/['\\]/, '\\\\\&'), "a'b".gsub("'", '\\\\\&'), "a'b".gsub(/'/, '\\\\&'), "a'b".gsub(/'/, '\\&\\&'), "ab".gsub(/(b)/, '\\\\\1\\\\1\0')
s = +"a'b"; s.gsub!(/['\\]/, '\\\\\&'); puts s
s = +"a'b"; s.gsub!(/['\\]/, '\\\\\\&'); puts s
puts "it's".gsub(/['\\]/) { '\\' + $& }
puts '\\\\\&', '\\\\\\&'
puts "John Smith".sub(/(?<f>\w+) (?<l>\w+)/, '\k<l>, \k<f>'), "abc".sub(/b/, "[\\`|\\'|\\0|\\9|\\k|\\q]"), "abc".gsub("b", "<\\&>"), "x.y".tr(".", "\\&")
begin; "a".sub(/(?<f>a)/, '\k<zz>'); rescue IndexError => e; p e.message; end
