# A web server for tests/nix/git.sh: the repositories under ROOT, by Git's own CGI program (under /plain/ as files, the protocol
# without shallow fetches), and Git LFS's batch API for the objects in ROOT/objects. What is under /private/ needs the user "u" with
# the password "p". Writes its port to PORT_FILE.
require "json"
require "open3"
require "socket"

root, port_file = ARGV
server = TCPServer.new("127.0.0.1", 0)
port = server.addr[1]
File.write(port_file + ".new", port.to_s)
File.rename(port_file + ".new", port_file)
loop do
  Thread.new(server.accept) do |client|
    method, path = client.gets.to_s.split(" ")
    headers = {}
    while (line = client.gets) && line != "\r\n"
      name, value = line.chomp.split(": ", 2)
      headers[name.downcase] = value
    end
    body = client.read(headers["content-length"].to_i)
    path, query = path.to_s.split("?", 2)
    path = path.to_s
    status = "200 OK"
    file = "#{root}#{path.sub(%r{\A/(private|plain)/}, "/")}"
    if path.start_with?("/private/") && headers["authorization"] != "Basic dTpw"
      status = "401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"test\""
      answer = ""
    elsif method == "POST" && path.end_with?(".git/info/lfs/objects/batch")
      objects = JSON.parse(body)["objects"].map do |object|
        next object.merge("error" => { "code" => 404, "message" => "no such object" }) unless File.exist?("#{root}/objects/#{object["oid"]}")
        where = { "href" => "http://127.0.0.1:#{port}/lfs/#{object["oid"]}", "header" => { "Authorization" => "Basic dDp0" } }
        object.merge("actions" => { "download" => where })
      end
      answer = JSON.generate({ "transfer" => "basic", "objects" => objects })
    elsif path.start_with?("/lfs/") && headers["authorization"] == "Basic dDp0" then answer = File.binread("#{root}/objects/#{File.basename(path)}")
    elsif path.end_with?("/git-upload-pack") || (path.end_with?("/info/refs") && !path.start_with?("/plain/"))
      env = { "GIT_PROJECT_ROOT" => root, "GIT_HTTP_EXPORT_ALL" => "1", "PATH_INFO" => file.delete_prefix(root), "QUERY_STRING" => query.to_s,
              "REQUEST_METHOD" => method, "CONTENT_TYPE" => headers["content-type"].to_s, "CONTENT_LENGTH" => body.bytesize.to_s,
              "HTTP_CONTENT_ENCODING" => headers["content-encoding"].to_s, "GIT_PROTOCOL" => headers["git-protocol"].to_s }
      about, answer = Open3.capture2(env, "git", "http-backend", stdin_data: body, binmode: true)[0].split("\r\n\r\n", 2)
      status = "#{about[/^Status: (.*?)\r?$/, 1] || "200 OK"}\r\n#{about.lines.grep(/^Content-Type/).join.strip}"
    elsif File.file?(file) && !path.include?("..") then answer = File.binread(file)
    else
      status = "404 Not Found"
      answer = ""
    end
    client.write("HTTP/1.1 #{status}\r\nContent-Length: #{answer.bytesize}\r\nConnection: close\r\n\r\n", answer)
    client.close
  rescue SystemCallError
    nil   # the client went away
  end
end
