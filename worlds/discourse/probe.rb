# frozen_string_literal: true

# Requests to the booted Discourse, run by scripts/world-discover.rb --probe: serializers and other code write methods as
# strings on first use, so a boot alone does not record them.
require 'stringio'

%w[/srv/status /site.json].each do |path|
  env = { 'REQUEST_METHOD' => 'GET', 'SCRIPT_NAME' => '', 'PATH_INFO' => path, 'QUERY_STRING' => '', 'SERVER_NAME' => 'localhost',
          'SERVER_PORT' => '80', 'SERVER_PROTOCOL' => 'HTTP/1.1', 'HTTP_HOST' => 'localhost', 'REMOTE_ADDR' => '127.0.0.1',
          'rack.url_scheme' => 'http', 'rack.input' => StringIO.new(+''), 'rack.errors' => $stderr }
  status, _headers, body = Rails.application.call(env)
  text = +''
  body.each { |part| text << part }
  body.close if body.respond_to?(:close)
  warn "probe #{path}: #{status}, #{text.bytesize} bytes"
end
