# The main program's own rescue inside ensure (the same regions as a method's): ARGV[0] picks the path, and the trail shows the
# order the clauses ran in. The ensure writes the result first, so an error that propagates still shows the trail.
class MainEnsError < StandardError
end

$log = ""
arg = ARGV[0]
out = nil
begin
  $log = $log + "b"
  raise MainEnsError, "top" if arg == "err"
  raise ArgumentError, "arg" if arg == "arg"
  out = "body:" + arg.to_s
rescue MainEnsError => e
  $log = $log + "r"
  out = "rescued:" + e.message
ensure
  $log = $log + "e"
  $stdout.write((out.nil? ? "<nil>" : out) + "|" + $log)
end
0
