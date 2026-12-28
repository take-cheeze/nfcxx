# Discourse production closed-world lowering additions:
# - multi-digit regex backreferences ($10..$12, nil past end)
# - standard Ruby globals ($0/$PROGRAM_NAME assignment, $-w, $>, $-I, $*, $,, $\, $@)
# - Kernel#Hash
# - Kernel#format / sprintf and Kernel#p with keyword arguments (and program overrides + $> redirect)
r = []

# 1. Multi-digit regex backreferences
"a-b-c-d-e-f-g-h-i-j-k-l" =~ /(a)-(b)-(c)-(d)-(e)-(f)-(g)-(h)-(i)-(j)-(k)-(l)/
r << [$9, $10, $11, $12, $13]

# 2. Standard Ruby globals and aliases
$0 = "discourse-prod"
r << [$0, $PROGRAM_NAME]
$-w = true
r << [$VERBOSE, $-w]
$-w = false
r << [$VERBOSE, $-w]
$-I << "extra_path"
r << [$LOAD_PATH.include?("extra_path"), $:.include?("extra_path"), $-I.include?("extra_path")]
r << $*.is_a?(Array)
r << [$,, $\]
r << $@.nil?
bt_ok = begin
  raise "boom"
rescue => _e
  $@.is_a?(Array)
end
r << bt_ok

# 3. Kernel#Hash
r << [Hash(nil), Hash([]), Hash({ a: 1 })]
hash_err = begin
  Hash(123)
rescue TypeError => e
  e.message
end
r << hash_err

# 4. format / sprintf with keyword arguments, plus a program override on another class
r << format("%{name}=%{val}", name: "k", val: 42)
r << sprintf("%<n>03d", n: 7)
class CustomFmt
  def format(a:)
    "custom:#{a}"
  end
  def run
    format(a: 99)
  end
end
r << CustomFmt.new.run

# 5. p with keyword arguments (redirecting $> / $stdout) and a program override
class Sink
  attr_reader :out
  def initialize
    @out = []
  end
  def write(s)
    @out << s
    s.bytesize
  end
end
sink = Sink.new
orig_out = $>
$> = sink
p_ret = p(k: 1)
$> = orig_out
r << [p_ret, sink.out.join]

class CustomP
  def p(x:)
    "custom_p:#{x}"
  end
  def run
    p(x: 5)
  end
end
r << CustomP.new.run

r
