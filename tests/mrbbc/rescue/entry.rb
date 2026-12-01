# Shared entry: ARGV[0] names the probe method, ARGV[1] its argument (~ for nil). The result is written, or the program
# ends with the uncaught error's status (1).
name = ARGV[0]
arg = ARGV[1] == "~" ? nil : ARGV[1]
out = nil
out = Probe.plain(arg) if name == "plain"
out = Probe.broad(arg) if name == "broad"
out = Probe.user_only(arg) if name == "user_only"
out = Probe.computed(arg) if name == "computed"
$stdout.write(out.nil? ? "<nil>" : out)
0
