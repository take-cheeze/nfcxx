# The names of the methods a CRuby C extension defines (rb_define_method and its siblings, rb_define_attr, rb_define_alias),
# one a line: the lowerer's --native-methods file, so that a call of one of them in the program goes to the native method
# (README.md). The names are read from the sources as text: a name the extension computes at run time is not found, and
# its call is then NoMethodError in the lowered program.
# usage: ruby gen_names.rb SOURCE.c... > names.txt
names = []
ARGV.each do |path|
  src = File.read(path)
  src.scan(/rb_define_(?:method|private_method|protected_method|singleton_method|module_function|global_function)\s*\(\s*(?:[^,"]+,\s*)?"([^"]+)"/) { names << $1 }
  src.scan(/rb_define_attr\s*\([^,]+,\s*"([^"]+)"\s*,\s*(\w+)\s*,\s*(\w+)\s*\)/) do |name, r, w|
    names << name if r != '0'
    names << "#{name}=" if w != '0'
  end
  src.scan(/rb_define_alias\s*\([^,]+,\s*"([^"]+)"/) { names << $1 }
end
puts names.uniq
