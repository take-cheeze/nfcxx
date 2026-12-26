# The program's dispatcher for calls a C extension makes by name (rb_funcall) to methods that are neither the program's nor
# an extension's: the runtime's builtins have no lookup by name at run time, so this writes a Ruby method that calls each
# name the extension may use, by argument count (0..3; `new` 0..8, psych's SyntaxError.new has six), for the lowerer to lower as ordinary calls (README.md).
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
  method_missing coerce abs floor ceil round succ each_pair each_key each_value each_char each_byte each_line times
  inject reduce find any? all? sort_by min_by max_by group_by flat_map each_slice each_with_object lock unlock arity nsec source dump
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
calls = ->(n, k, blk) do
  args = (0...k).map { |i| "args[#{i}]" }
  if n == '[]=' then k == 2 && !blk ? "recv[#{args[0]}] = #{args[1]}" : nil
  elsif %w[~ ! -@ +@].include?(n) then k == 0 && !blk ? "#{n[0] == '-' || n[0] == '+' ? n[0] : n}recv" : nil  # unary operators: ~recv, -recv
  else "recv.#{n}(#{(args + (blk ? ['&blk'] : [])).join(', ')})"
  end
end
# each candidate twice: without a block, and passing the block the C code gave (rb_block_call, rb_funcall_with_block)
cands = []
names.each { |n| (0..(n == 'new' ? 8 : 3)).each { |k| [false, true].each { |b| c = calls.(n, k, b); cands << [n, k, b, c] if c } } }
probe = File.join(workdir, 'send_probe.rb')
File.write(probe, cands.each_with_index.map { |(_, _, _, c), i| "def __cx_probe#{i}(recv, args, &blk)\n  #{c}\nend\n" }.join + "nil\n")
rite = File.join(workdir, 'send_probe.rite')
system(mrbc, '-o', rite, probe) or abort "gen_send.rb: #{mrbc} failed on the probe"
report = IO.popen([lower, '--report-all', rite], err: File::NULL, &:read)
refused = report.scan(/\(__cx_probe(\d+)\): refused/).flatten.map(&:to_i)
accepted = cands.each_with_index.reject { |_, i| refused.include?(i) }.map(&:first)
puts '# The CRuby layer\'s dispatcher (tests/mrbbc/runtime/cruby_compat/gen_send.rb): written, not edited.'
puts 'def __nfcx_cruby_send(recv, name, args, &blk)'
puts '  n = args.size'
# by the name's length, then the name: a call compares a few of the names and not all of them
puts '  case name.size'
accepted.group_by { |n, *| n.size }.each do |size, same|
  puts "  when #{size}"
  puts '    case name'
  same.group_by(&:first).each do |n, list|
    puts "    when :#{n.match?(/\A[a-z_]\w*[?!]?\z/) ? n : "\"#{n}\""}"
    puts '      case n'
    list.group_by { |c| c[1] }.each do |k, forms|
      plain = forms.find { |f| !f[2] }
      with = forms.find { |f| f[2] }
      if plain && with then puts "      when #{k} then return blk ? #{with[3]} : #{plain[3]}"
      elsif plain then puts "      when #{k} then return #{plain[3]} unless blk"
      else puts "      when #{k} then return #{with[3]} if blk"
      end
    end
    puts '      end'
  end
  puts '    end'
end
puts '  end'
puts '  :__nfcx_cruby_nosend__'
puts 'end'
# The sources the extension evaluates by rb_eval_string, when the call's argument is a string literal (one, or adjacent ones):
# each is compiled here, as the body of a method the layer calls with the same source. Any other source stays an error.
ESCAPES = { 'n' => "\n", 't' => "\t", '"' => '"', "'" => "'", '\\' => '\\' }.freeze
evals = sources.flat_map do |path|
  File.read(path).scan(/\brb_eval_string(?:_protect)?\s*\(\s*((?:"(?:[^"\\\n]|\\.)*"\s*)+)/).map do |(lits)|
    lits.scan(/"((?:[^"\\\n]|\\.)*)"/).flatten.join.gsub(/\\(.)/) { ESCAPES.fetch($1) }
  end
end.uniq
unless evals.empty?
  puts 'def __nfcx_cruby_eval(src)'
  puts '  case src'
  evals.each { |code| puts "  when #{code.dump}\n    return begin\n#{code}\n    end" }
  puts '  end'
  puts '  :__nfcx_cruby_nosend__'
  puts 'end'
end
