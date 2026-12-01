# Shared entry for the production key builder: decodes the argument tokens, builds the key, and writes it.
def decode_token(token)
  if token == "nil"
    nil
  elsif token == "true"
    true
  elsif token == "false"
    false
  elsif token == "<empty>"
    ""
  else
    token
  end
end
values = ARGV.map { |token| decode_token(token) }
$stdout.write(Middleware::AnonymousCache.build_cache_key(ProductionKeyHelper.new(values)))
0
