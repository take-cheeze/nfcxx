# puma's HTTP/1.1 request parser (the gem's C extension puma_http11, without its OpenSSL part), under CRuby and lowered
def show(label)
  value = yield
  puts "#{label}: #{value.inspect}"
rescue StandardError => e
  puts "#{label}: #{e.class}: #{e.message}"
end

def parse(req)
  parser = Puma::HttpParser.new
  env = {}
  n = parser.execute(env, req, 0)
  [n, parser.finished?, parser.error?, env.keys.sort.map { |k| "#{k}=#{env[k]}" }, parser.body]
end

show('get') { parse("GET /path/to?q=1&r=2#frag HTTP/1.1\r\nHost: example.com\r\nUser-Agent: t\r\nAccept: */*\r\n\r\n") }
show('post body') { parse("POST /submit HTTP/1.0\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n\r\nhello") }
show('repeated header') { parse("GET / HTTP/1.1\r\nX-A: 1\r\nX-A: 2\r\n\r\n") }
show('partial') { p = Puma::HttpParser.new; e = {}; [p.execute(e, "GET / HT", 0), p.finished?, p.nread] }
show('bad') { parse("NOT A REQUEST\r\n\r\n") }
show('reset') { p = Puma::HttpParser.new; p.execute({}, "GET / HTTP/1.1\r\n\r\n", 0); p.reset; [p.finished?, p.nread] }
show('error class') { Puma::HttpParserError.ancestors.include?(StandardError) }
