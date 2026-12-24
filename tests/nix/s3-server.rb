# An HTTPS server for tests/nix/s3.sh that checks AWS Signature Version 4 as S3 does, and "elsewhere", a second port that a bucket sends its clients to.
# s3-server.rb DIR CERT KEY PORT_FILE LOG: objects are files in DIR. Every request is logged: method, path, status and which secrets it had.
#   /private/KEY: signed by AKTEST with "SECRETkey/+1", or by AKTEMP with "SECRETtemp" and the token "SECRETtoken";
#   /stock/KEY: the same, also without the hash of the contents;
#   /public/KEY: anybody may read; /moved/KEY: a redirect to elsewhere; /plain/KEY: no S3, but a name and password for writing
require "openssl"
require "socket"
require "time"
require "fileutils"

dir, cert, key, port_file, log = ARGV
context = OpenSSL::SSL::SSLContext.new
context.cert = OpenSSL::X509::Certificate.new(File.read(cert))
context.key = OpenSSL::PKey.read(File.read(key))
tcp = Array.new(2) { TCPServer.new("127.0.0.1", 0) }
File.write(port_file + ".new", tcp.map { |t| t.addr[1] }.join(" "))
File.rename(port_file + ".new", port_file)
KEYS = { "AKTEST" => ["SECRETkey/+1", nil], "AKTEMP" => ["SECRETtemp", "SECRETtoken"] }.freeze
lock = Mutex.new

# nil, or S3's code for what is wrong
check = lambda do |method, path, headers, body|
  kind = path.split("/")[1]
  auth = headers["authorization"].to_s
  m = auth.match(%r{\AAWS4-HMAC-SHA256 Credential=([^/]+)/(\d{8})/([^/]+)/s3/aws4_request, ?SignedHeaders=([^,]+), ?Signature=(\h{64})\z}) or next "AccessDenied"
  id, day, region, signed, signature = m.captures
  secret, token = KEYS[id]
  next "InvalidAccessKeyId" unless secret
  next "AuthorizationHeaderMalformed" unless region == "eu-test-1"
  next "InvalidToken" unless headers["x-amz-security-token"] == token
  names = signed.split(";")
  next "AccessDenied" unless names == names.sort && names.include?("host") && (headers.keys.grep(/\Ax-amz-/) - names).empty?
  date = headers["x-amz-date"].to_s
  next "RequestTimeTooSkewed" unless date.start_with?(day) && (Time.now - Time.strptime(date, "%Y%m%dT%H%M%S%z")).abs < 900
  sum = headers["x-amz-content-sha256"].to_s
  next "XAmzContentSHA256Mismatch" unless (sum == "UNSIGNED-PAYLOAD" && kind != "private") || sum == OpenSSL::Digest::SHA256.hexdigest(body)
  # the canonical path is the encoded one of the key, not what was sent
  key = path.gsub(/%(\h\h)/) { $1.hex.chr }.gsub(%r{[^A-Za-z0-9\-._~/]}) { |c| format("%%%02X", c.ord) }
  canonical = [method, key, "", *names.map { |n| "#{n}:#{headers[n].strip}" }, "", signed, sum].join("\n")
  scope = "#{day}/#{region}/s3/aws4_request"
  text = ["AWS4-HMAC-SHA256", date, scope, OpenSSL::Digest::SHA256.hexdigest(canonical)].join("\n")
  k = [day, region, "s3", "aws4_request"].reduce("AWS4#{secret}") { |a, b| OpenSSL::HMAC.digest("SHA256", a, b) }
  OpenSSL::HMAC.hexdigest("SHA256", k, text) == signature ? nil : "SignatureDoesNotMatch"
end

serve = lambda do |which, client|
  method, path = client.gets.to_s.split(" ")
  headers = {}
  while (line = client.gets) && line != "\r\n"
    name, value = line.split(":", 2)
    headers[name.downcase] = value.strip
  end
  client.write("HTTP/1.1 100 Continue\r\n\r\n") if headers["expect"]
  body = client.read(headers["content-length"].to_i)
  kind = path.split("/")[1]
  file = File.join(dir, path.gsub(/%(\h\h)/) { $1.hex.chr })
  answer = ""
  status =
    if which == 1 then "404 Not Found"
    elsif path.include?("..") then "400 Bad Request"
    elsif kind == "moved" then "307 Temporary Redirect\r\nLocation: https://localhost:#{tcp[1].addr[1]}#{path}"
    elsif %w[private stock].include?(kind) && (code = check.call(method, path, headers, body))
      answer = "<?xml version=\"1.0\"?>\n<Error><Code>#{code}</Code><Message>no</Message></Error>"
      "403 Forbidden"
    elsif method == "PUT" && kind == "plain" && headers["authorization"] != "Basic #{["u:SECRETword"].pack("m0")}" then "401 Unauthorized"
    elsif method == "PUT" && kind == "public" then "403 Forbidden"
    elsif method == "PUT"
      FileUtils.mkdir_p(File.dirname(file))
      File.binwrite(file, body)
      "200 OK"
    elsif File.file?(file)
      answer = File.binread(file)
      "200 OK"
    else "404 Not Found"
    end
  had = [("signed" if headers["authorization"].to_s.start_with?("AWS4")), ("password" if headers["authorization"].to_s.start_with?("Basic")),
         ("token" if headers["x-amz-security-token"])].compact.join("+")
  lock.synchronize { File.open(log, "a") { |f| f.puts("#{%w[bucket elsewhere][which]} #{method} #{path} #{status[0, 3]} [#{had}] #{headers["content-type"]}".strip) } }
  client.write("HTTP/1.1 #{status}\r\nContent-Length: #{answer.bytesize}\r\nConnection: close\r\n\r\n", method == "HEAD" ? "" : answer)
  client.close
rescue SystemCallError, OpenSSL::SSL::SSLError
  nil   # the client went away
end
tcp.each_with_index.map do |t, which|
  server = OpenSSL::SSL::SSLServer.new(t, context)
  Thread.new do
    loop do
      Thread.new(server.accept) { |client| serve.call(which, client) }
    rescue OpenSSL::SSL::SSLError
      nil
    end
  end
end.each(&:join)
