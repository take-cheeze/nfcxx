#!/usr/bin/env ruby
# Writes tests/mrbbc/runtime/mrbbc_core_methods.inc: CRuby's public and protected instance methods of the core classes and
# modules below, for method_defined?, instance_methods and respond_to? of a builtin class (mrbrt.c, core_public_method).
# Per class: the methods it defines itself (instance_methods(false)), its ancestors among the lines (up to
# Object), and the ancestors' methods it undefines; mrbrt.c finds an inherited method through the ancestors' lines, so each
# name is stored once, for the class that defines it. Run it with the CRuby the runtime follows (3.3):
#
#   ruby scripts/mrbbc-core-methods.rb
CLASSES = %w[
  Object BasicObject Kernel Comparable Enumerable Numeric Integer Float Rational Complex String Symbol Array Hash Range
  Proc Method UnboundMethod NilClass TrueClass FalseClass Module Class Exception StandardError IndexError StopIteration
  Regexp MatchData Struct Data Time
  Enumerator Fiber Random Random::Base Random::Formatter Set Encoding
].freeze

root = File.expand_path('..', __dir__)
list = ->(names) { names.empty? ? '" \0"' : "\" #{names.map(&:to_s).sort.join(' ')} \\0\"" }
own = CLASSES.to_h { |name| [name, Object.const_get(name).instance_methods(false)] }
out = +"/* CRuby #{RUBY_VERSION[/\A\d+\.\d+/]}'s public and protected instance methods of the core classes. Each class is four strings: its name, its\n" \
       " * own methods (instance_methods(false)), its ancestors with a line here (up to Object) and the methods of\n" \
       " * those that it undefines. A list is the names between spaces (in_name_list); the empty name ends the table. Generated\n" \
       " * by scripts/mrbbc-core-methods.rb. */\n" \
       "static const char mrbbc_core_methods[] =\n"
CLASSES.each do |name|
  k = Object.const_get(name)
  up = (k.ancestors - [k]).map(&:name)
  missing = up - CLASSES
  abort "#{name}: its ancestors #{missing.join(', ')} have no line" unless missing.empty?
  up = up[0..up.index('Object')] if up.include?('Object')
  inherited = (up - ['Object']).flat_map { |a| own[a] }.uniq
  undefined = inherited - k.instance_methods
  # what mrbrt.c computes from the lines must be the class's instance_methods
  all = own[name] | (inherited - undefined) | (up.include?('Object') ? Object.instance_methods : [])
  abort "#{name}: the lines give #{(all - k.instance_methods) + (k.instance_methods - all)} wrongly" unless all.sort == k.instance_methods.sort
  out << "    \"#{name}\\0\"\n    #{list.(own[name])}\n    #{list.(up)}\n    #{list.(undefined)}\n"
end
out << "    ;\n"
File.write(File.join(root, 'tests/mrbbc/runtime/mrbbc_core_methods.inc'), out)
puts "#{CLASSES.size} classes, #{out.bytesize} bytes"
