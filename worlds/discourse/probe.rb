# frozen_string_literal: true

# Requests to the booted Discourse, run by scripts/world-discover.rb --probe: serializers, templates and other code write
# methods as strings on first use, so a boot alone does not record them. A page that needs what this checkout has not built
# (the JavaScript bundles, libvips) answers 500 and records what ran up to there.
require 'stringio'

PROBE_PAGES = %w[
  /srv/status /site.json /site/basic-info.json /site/statistics.json /about.json /latest.json /top.json /categories.json
  /tags.json /posts.json /badges.json /groups.json /u/system.json /directory_items.json?period=all&order=likes_received
  /search.json?q=welcome /session/csrf.json /emojis.json /hashtags.json /t/1.json /c/1.json /nonexistent.json
  /robots.txt /manifest.webmanifest /opensearch.xml /latest.rss /sitemap.xml
  / /latest /categories /about /login /t/1
].freeze

PROBE_PAGES.each do |uri|
  path, query = uri.split('?', 2)
  # REQUEST_URI is part of the key of Discourse's cache of anonymous answers
  env = { 'REQUEST_METHOD' => 'GET', 'SCRIPT_NAME' => '', 'PATH_INFO' => path, 'REQUEST_URI' => uri, 'QUERY_STRING' => query.to_s,
          'SERVER_NAME' => 'localhost', 'SERVER_PORT' => '80', 'SERVER_PROTOCOL' => 'HTTP/1.1', 'HTTP_HOST' => 'localhost',
          'REMOTE_ADDR' => '127.0.0.1', 'rack.url_scheme' => 'http', 'rack.input' => StringIO.new(+''), 'rack.errors' => $stderr }
  status, _headers, body = Rails.application.call(env)
  text = +''
  body.each { |part| text << part }
  body.close if body.respond_to?(:close)
  warn "probe #{uri}: #{status}, #{text.bytesize} bytes"
end
