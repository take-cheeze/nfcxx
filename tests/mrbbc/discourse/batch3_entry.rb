# Entry point for tests/bc2cpp/mrbbc_discourse_batch3.rb: the pinned middleware/default_headers.rb,
# middleware/processing_request.rb and backup_restore/factory.rb, with batch3_fixtures.rb.
#
#   GROUP   one of headers, processing, factory
case ARGV[0]
when 'headers'
  $default_headers = { 'X-Frame-Options' => 'DENY', 'X-XSS-Protection' => '1', 'X-Other' => 'o' }
  html = Middleware::DefaultHeaders.new(->(_env) { [200, { 'Content-Type' => 'text/html', 'X-Other' => 'mine' }, ['b']] })
  status, headers, body = html.call({})
  puts status, headers.to_a.inspect, body.inspect
  plain = Middleware::DefaultHeaders.new(->(_env) { [404, { 'Content-Type' => 'text/plain' }, []] })
  status, headers, body = plain.call({})
  puts status, headers.to_a.inspect, body.inspect
  bare = Middleware::DefaultHeaders.new(->(_env) { [204, {}, []] })
  puts bare.call({})[1].to_a.inspect
  keep = Middleware::DefaultHeaders.new(->(_env) { [200, { 'Content-Type' => 'text/html', 'Cross-Origin-Opener-Policy' => 'unsafe-none' }, []] })
  puts keep.call({})[1].to_a.inspect
when 'processing'
  seen = nil
  app = lambda do |env|
    seen = Thread.current['discourse.processing_request']
    [200, {}, [env['REQUEST_QUEUE_SECONDS'].class.to_s]]
  end
  middleware = Middleware::ProcessingRequest.new(app)
  puts middleware.call({}).to_a.inspect, seen.inspect, Thread.current['discourse.processing_request'].inspect
  puts middleware.call({ 'HTTP_X_REQUEST_START' => 't=1.5' })[2].inspect
  puts middleware.call({ 'HTTP_X_REQUEST_START' => '1500' })[2].inspect
  env = { 'HTTP_X_REQUEST_START' => 't=0' }
  middleware.call(env)
  puts (env['REQUEST_QUEUE_SECONDS'] > 1_000_000), env.key?('REQUEST_QUEUE_SECONDS')
  failing = Middleware::ProcessingRequest.new(->(_env) { raise 'boom' })
  begin
    failing.call({})
  rescue => e
    puts e.message, Thread.current['discourse.processing_request'].inspect
  end
when 'factory'
  factory = BackupRestore::Factory.new(user_id: 7, client_id: 'c1')
  puts factory.logger.inspect, factory.logger.equal?(factory.logger)
  puts factory.create_system_interface.inspect
  puts factory.create_uploads_restorer.inspect
  puts factory.create_database_restorer('db').inspect
  puts factory.create_meta_data_handler('a.tgz', '/tmp/x').inspect
  puts factory.create_backup_file_handler('a.tgz', 'db', :local).inspect
  puts BackupRestore::Factory.new.logger.inspect
end
