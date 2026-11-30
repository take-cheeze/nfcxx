# Entry shared by the Ruby loader and the mrbbc build. nfcxx-state.rb must be loaded first.
sep = "\x1e"

state = NfcxxState.new
current = nil
ARGV.each do |arg|
  if arg == sep
    state.add(*current) if current
    current = nil
  elsif current.nil?
    current = [arg]
  else
    current << arg
  end
end
state.add(*current) if current
$stdout.write(state.records)
