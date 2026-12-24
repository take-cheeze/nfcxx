# HTTPS servers for tests/nix/tokens.sh: a forge that wants a token, and "elsewhere", a second port that it sends some downloads to.
# token-server.rb ARCHIVE CERT KEY PORT_FILE LOG REV [PORT]: every request is logged with the headers that can carry a secret.
#   OWNER/moved: the archive is elsewhere; OWNER/around: at another path of the same port; OWNER/file: a redirect to a file: URL;
#   OWNER/loop: to itself; other names: here. OWNER/both...: only with a second such request waiting, else 404 after five seconds. Without a login the forge knows no repository but those of "open".
require "json"
require "openssl"
require "socket"

archive, cert, key, port_file, log, rev, port = ARGV
context = OpenSSL::SSL::SSLContext.new
context.cert = OpenSSL::X509::Certificate.new(File.read(cert))
context.key = OpenSSL::PKey.read(File.read(key))
ports = {}
servers = [["forge", port.to_i], ["elsewhere", 0]].map do |name, wanted|
  tcp = TCPServer.new("127.0.0.1", wanted)
  ports[name] = tcp.addr[1]
  [name, OpenSSL::SSL::SSLServer.new(tcp, context)]
end
File.write(port_file + ".new", ports.values.join(" "))
File.rename(port_file + ".new", port_file)
lock = Mutex.new
both = 0
serve = lambda do |name, client|
  _, path = client.gets.to_s.split(" ")
  secrets = []
  while (line = client.gets) && line != "\r\n"
    secrets << line.strip if line.match?(/\A(authorization|private-token|cookie):/i)
  end
  lock.synchronize { File.open(log, "a") { |f| f.puts("#{name} #{path} [#{secrets.join(", ")}]") } }
  status = "200 OK"
  body = File.binread(archive)
  to = nil
  if name == "forge" && !path.start_with?("/again/")
    if secrets.empty? && !path.match?(%r{[/=]open(/|%2F)}) then status = "404 Not Found"
    elsif path.include?("both")
      lock.synchronize { both += 1 }
      100.times { both < 2 && sleep(0.05) }
      status = "404 Not Found" if both < 2
      sleep 0.2
      both = 0
    elsif path.include?("moved") then to = "https://localhost:#{ports["elsewhere"]}/download?key=once"
    elsif path.include?("around") then to = "/again/download"
    elsif path.include?("file") then to = "file:///etc/passwd"
    elsif path.include?("loop") then to = path
    elsif path.include?("/commits/") then body = JSON.generate({ "sha" => rev, "commit" => { "tree" => { "sha" => rev } } })   # for stock Nix
    elsif path.include?("/commits?") then body = JSON.generate([{ "id" => rev }])
    elsif path.end_with?("/info/refs") then body = "#{rev}\trefs/heads/main\n"
    elsif path.match?(%r{\A/[^/]+/[^/]+/HEAD\z}) then body = "ref: refs/heads/main\n"
    end
  end
  status = "302 Found\r\nLocation: #{to}" if to
  body = "" if to || status.start_with?("404")
  client.write("HTTP/1.1 #{status}\r\nContent-Length: #{body.bytesize}\r\nConnection: close\r\n\r\n", body)
  client.close
rescue SystemCallError, OpenSSL::SSL::SSLError
  nil   # the client went away
end
servers.map do |name, server|
  Thread.new do
    loop do
      Thread.new(server.accept) { |client| serve.call(name, client) }
    rescue OpenSSL::SSL::SSLError
      nil
    end
  end
end.each(&:join)
