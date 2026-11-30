# Shared entry for the original Discourse methods and the native extracted-method adapter.
mode = ARGV[0]
input = ARGV.size > 1 ? ARGV[1] : nil
value = if mode == "git"
  GitUrl.normalize(input)
elsif mode == "query"
  BrowserPageviewEventUrlNormalizer.send(:filter_query, fixture_query(input))
else
  BrowserPageviewEventUrlNormalizer.send(:normalized_path, FixtureUri.new(input))
end
$stdout.write(value)
0
