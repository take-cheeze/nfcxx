# ruby toml.rb NFCNIX: builtins.fromTOML against toml.json, what stock Nix 2.34.6 made of each text: [TOML, value or null for an error,
# the same with the feature parse-toml-timestamps where that differs]. An empty set that Nix showed as «repeated» is { } there.
require "json"
require "open3"
Encoding.default_external = "UTF-8"
nix = ARGV[0]
cases = JSON.parse(File.read(File.join(__dir__, "toml.json"), encoding: "UTF-8"))
run = lambda do |texts, dates|
  flags = dates ? ["--extra-experimental-features", "parse-toml-timestamps"] : []
  Open3.capture3(nix, "eval", "--impure", *flags, "--expr", "map builtins.fromTOML (builtins.fromJSON (builtins.readFile \"/dev/stdin\"))",
                 stdin_data: JSON.generate(texts))
end
[false, true].each do |dates|
  want = cases.map { |c| [c[0], dates && c.size > 2 ? c[2] : c[1]] }
  good, wrong = want.partition { |c| c[1] }
  out, err, = run.call(good.map(&:first), dates)
  if out.strip != "[ #{good.map(&:last).join(" ")} ]"
    puts err
    good.each { |text, value| (got = run.call([text], dates)[0].strip) == "[ #{value} ]" or puts "#{text.inspect}: #{got}, not #{value}" }
  end
  wrong = wrong.select { |c| cases.assoc(c[0]).size > 2 } if dates   # the others are wrong with dates too
  queue = Queue.new(wrong.map(&:first)).close
  Array.new(4) do
    Thread.new { while (text = queue.pop) do puts "#{text.inspect}: no error" if run.call([text], dates)[2].exitstatus != 1 end }
  end.each(&:join)
end
