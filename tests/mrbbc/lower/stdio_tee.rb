# $stdout and $stderr as values (rpg-maker-clone's error_report.rb): IO's puts, print, write, << and flush on the standard
# streams, a wrapper of the program's assigned to $stdout and $stderr that records what goes through it and forwards it
# (with a splat of the arguments), Kernel#puts and print going through the wrapper while it is $stdout, and STDOUT staying
# the stream ($stderr is set to STDOUT before it is wrapped, so its output is compared too). The wrapper defines puts and
# print, so a self call of them elsewhere is still Kernel's.
class Tee
  attr_reader :io, :seen

  def initialize(io)
    @io = io
    @seen = []
  end

  def write(*args)
    args.each { |a| @seen << a.to_s }
    @io.write(*args)
  end

  def print(*args)
    args.each { |a| @seen << a.to_s }
    @io.print(*args)
  end

  def puts(*args)
    @seen << args.size
    @io.puts(*args)
  end

  def <<(text)
    @seen << text.to_s
    @io << text
    self
  end

  def flush
    @io.flush
  end
end

module Report
  @installed = false

  def self.install
    return false if @installed
    @installed = true
    $stderr = Tee.new($stderr)
    true
  end
end

def say(x)
  puts "say #{x}"
end

out = $stdout
r = [out.write("a", 1, "\n"), out.print("b\n"), out.puts("c", ["d", nil]), (out << "e" << "\n").equal?(out), out.flush.equal?(out)]
say 1
tee = Tee.new($stdout)
$stdout = tee
puts "f", 2
print "g", "\n"
say 3
$stdout.write("h\n")
$stdout << "i\n"
$stdout.flush
STDOUT.puts "j"
$stdout = STDOUT
puts "k"
err = $stderr
$stderr = STDOUT
r += [err.equal?(STDERR), Report.install, Report.install, $stderr.class, $stderr.io.equal?(STDOUT)]
$stderr.puts "via stderr"
$stderr.print "printed", "\n"
r += [tee.seen, $stderr.seen, $stdout.equal?(STDOUT)]
r
