# web-server.rb PORT-FILE LOG: a web server that behaves badly, for web.sh. LOG gets the requests that say something: METHOD PATH [RANGE].
require "socket"
server = TCPServer.new("127.0.0.1", 0)
File.write("#{ARGV[0]}.new", server.addr[1].to_s)
File.rename("#{ARGV[0]}.new", ARGV[0])
BODY = Array.new(40_000) { |i| "line #{i}\n" }.join
seen = Hash.new(0)
lock = Mutex.new
loop do
  Thread.new(server.accept) do |s|
    while (line = s.gets)
      verb, path = line.split
      headers = {}
      while (h = s.gets) && h != "\r\n"
        k, v = h.chomp.split(": ", 2)
        headers[k.downcase] = v
      end
      posted = s.read(headers["content-length"].to_i)
      n = lock.synchronize do
        File.write(ARGV[1], "#{verb} #{path}#{" #{headers["range"]}" if headers["range"]}#{" #{posted.size}" unless posted.empty?}\n", mode: "a")
        seen[path] += 1
      end
      say = ->(status, body = "", more = "") { s.write("HTTP/1.1 #{status} x\r\nContent-Length: #{body.size}\r\n#{more}\r\n#{body}") }
      case path
      when "/good" then say.(200, "good\n")
      when "/empty" then say.(200)
      when "/busy" then n < 3 ? say.(503, "busy", "Retry-After: 1\r\n") : say.(200, "good\n")
      when "/always-busy" then say.(503, "busy")
      when "/gone" then say.(404, "a page that is no answer")
      when "/to-good" then say.(302, "", "Location: /good\r\n")
      when "/to-file" then say.(302, "", "Location: file:///etc/passwd\r\n")
      when "/around" then say.(302, "", "Location: /around\r\n")
      when "/breaks", "/breaks-no-range"   # the first two answers end in the middle
        from = path == "/breaks" ? headers["range"].to_s[/\d+/].to_i : 0
        rest = BODY[from..]
        s.write("HTTP/1.1 #{from.zero? ? 200 : 206} x\r\nContent-Length: #{rest.size}\r\n#{"Content-Range: bytes #{from}-#{BODY.size - 1}/#{BODY.size}\r\n" unless from.zero?}\r\n")
        s.write(n < 3 ? rest[0, 100_000] : rest)
        break if n < 3
      when "/closes" then break if n < 2
                          say.(200, "good\n")
      when "/silent" then sleep 30
      else
        file = File.join("cache", path)   # a binary cache; its archives break off once
        data = File.file?(file) && File.binread(file)
        if !data then say.(404)
        elsif path.include?("/nar/") && n < 2
          s.write("HTTP/1.1 200 x\r\nContent-Length: #{data.size}\r\n\r\n#{data[0, data.size / 2]}")
          break
        elsif (from = headers["range"].to_s[/\d+/])
          say.(206, data[from.to_i..], "Content-Range: bytes #{from}-#{data.size - 1}/#{data.size}\r\n")
        else say.(200, data)
        end
      end
    end
  rescue Errno::EPIPE, Errno::ECONNRESET
    nil
  ensure
    s.close
  end
end
