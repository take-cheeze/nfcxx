# The program's dispatcher for calls a C extension makes by name (rb_funcall) to methods that are neither the program's nor
# an extension's: the runtime's builtins have no lookup by name at run time, so this writes a Ruby method that calls each
# name the extension may use, by argument count (0..3), for the lowerer to lower as ordinary calls (README.md).
# The names: those the sources intern as literals (rb_intern("x"), rb_intern2, CONST_ID, rb_funcall's ID literals), and
# CORE, the core methods C code commonly calls by name. A name the dispatcher does not have gives :__nfcx_cruby_nosend__, and
# rb_funcall then raises NoMethodError.
# The lowerer lowers a builtin only at the argument counts it takes, so each candidate call (a name and a count) is probed
# first: one method per candidate, lowered once with --report-all, and those it refuses are left out.
# usage: ruby gen_send.rb MRBC LOWER WORKDIR SOURCE.c... > send.rb   (the program is lowered with send.rb prepended)
CORE = %w[
  instance_variable_get instance_variable_set instance_variables send public_send method respond_to? is_a? kind_of?
  to_s to_str to_a to_ary to_h to_hash to_i to_int to_f to_sym to_proc inspect hash eql? equal? == === =~ <=> + - * / %
  ** < <= > >= << >> & | ^ [] []= size length count empty? each each_with_index map select reject include? key? keys
  values fetch dig first last push pop shift unshift concat join split strip downcase upcase sub gsub start_with?
  end_with? freeze frozen? dup clone class name message backtrace call new allocate superclass ancestors const_get
  method_missing coerce abs floor ceil round succ
].freeze
METHOD = /\A(?:[a-z_][A-Za-z0-9_]*[?!]?|\[\]=?|[-+*\/%<>=!~^&|]+|\*\*|<=>|===?|=~)\z/
mrbc, lower, workdir, *sources = ARGV
abort 'usage: gen_send.rb MRBC LOWER WORKDIR SOURCE.c...' if sources.empty?
names = CORE.dup
sources.each do |path|
  src = File.read(path)
  src.scan(/rb_intern(?:2|_const)?\s*\(\s*"([^"]+)"/) { names << $1 }
  src.scan(/CONST_ID\s*\(\s*\w+\s*,\s*"([^"]+)"/) { names << $1 }
end
names = names.uniq.select { |n| n.match?(METHOD) && !n.end_with?('=') || %w[[]= == === <= >= !=].include?(n) }
calls = ->(n, k) do
  args = (0...k).map { |i| "args[#{i}]" }.join(', ')
  if n == '[]=' then k == 2 ? "recv[#{args.split(', ')[0]}] = #{args.split(', ')[1]}" : nil
  else "recv.#{n}(#{args})"
  end
end
cands = []
names.each { |n| (0..3).each { |k| c = calls.(n, k); cands << [n, k, c] if c } }
probe = File.join(workdir, 'send_probe.rb')
File.write(probe, cands.each_with_index.map { |(_, _, c), i| "def __cx_probe#{i}(recv, args)\n  #{c}\nend\n" }.join + "nil\n")
rite = File.join(workdir, 'send_probe.rite')
system(mrbc, '-o', rite, probe) or abort "gen_send.rb: #{mrbc} failed on the probe"
report = IO.popen([lower, '--report-all', rite], err: File::NULL, &:read)
refused = report.scan(/\(__cx_probe(\d+)\): refused/).flatten.map(&:to_i)
accepted = cands.each_with_index.reject { |_, i| refused.include?(i) }.map(&:first)
puts '# The CRuby layer\'s dispatcher (tests/mrbbc/runtime/cruby_compat/gen_send.rb): written, not edited.'
puts 'def __nfcx_cruby_send(recv, name, args)'
puts '  n = args.size'
puts '  case name'
accepted.group_by(&:first).each do |n, list|
  puts "  when :#{n.match?(/\A[a-z_]\w*[?!]?\z/) ? n : "\"#{n}\""}"
  puts '    case n'
  list.each { |_, k, c| puts "    when #{k} then return #{c}" }
  puts '    end'
end
puts '  end'
puts '  :__nfcx_cruby_nosend__'
puts 'end'
