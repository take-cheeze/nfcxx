# Entry point for tests/bc2cpp/mrbbc_discourse_app_more.rb: the pinned i18n/backend/fallback_locale_list.rb,
# middleware/enforce_hostname.rb, middleware/track_view_session_id_injector.rb, compression/pipeline.rb,
# site_settings/hidden_provider.rb, discourse_mcp/output_schema.rb, onebox/mixins/github_body.rb, group_lookup.rb,
# nested_replies/ancestor_walker.rb, disk_space.rb, guardian/ensure_magic.rb and pbkdf2.rb, with the fixtures of
# app_more_fixtures.rb.
#
#   GROUP   one of web, settings, data, guard
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

class GithubIssue
  include Onebox::Mixins::GithubBody
end

class Guard
  include EnsureMagic

  def can_edit?(post) = post == :own
  def can_see?(obj) = obj != :secret
  def can_flag?(*args) = args.size == 2
end

case ARGV[0]
when 'web'
  app = ->(env) { [200, env.dup, ['body']] }
  host = Middleware::EnforceHostname.new(app)
  [{ 'HTTP_HOST' => 'alt.example.com', 'HTTP_X_FORWARDED_HOST' => 'evil.example' },
   { 'HTTP_HOST' => 'evil.example' }, {}].each do |env|
    status, seen, = host.call(env)
    puts [status, seen].inspect
  end
  page = ->(env) { [200, { 'Discourse-Track-View-Session-Id-Placeholder' => '%SID%', 'X' => env[:x] }, ['a %SID% b', 'c', :d]] }
  inject = Middleware::TrackViewSessionIdInjector.new(page, {})
  puts inject.call(x: 1).inspect
  plain = Middleware::TrackViewSessionIdInjector.new(->(_env) { [304, { 'Y' => '2' }, ['%SID%']] })
  puts plain.call({}).inspect
  pipeline = Compression::Pipeline.new([Compression::Fake.new('.tar'), Compression::Fake.new('.gz')])
  puts pipeline.extension, pipeline.compress('/tmp/backups', 'site-2024'), pipeline.is_a?(Compression::Strategy)
  puts pipeline.decompress('/restore', '/tmp/backups/site.tar.gz', 1024), FileUtils.removed.inspect
  puts Compression::Pipeline.new([]).extension.inspect, Compression::Pipeline.new([]).compress('/x', 'y').inspect
when 'settings'
  list = I18n::Backend::FallbackLocaleList.new
  puts list[:pt_BR].inspect, list['zh_TW'].inspect, list[:en].inspect, list[:en_GB].inspect, list[:ja].inspect
  puts list.is_a?(Hash), list.size
  hidden = SiteSettings::HiddenProvider.new
  hidden.add_hidden(:max_users)
  hidden.add_hidden(:min_posts)
  hidden.add_hidden(:max_users)
  puts hidden.all.inspect
  hidden.remove_hidden(:min_posts)
  UpcomingChanges.hidden = %i[beta_feature max_users]
  puts hidden.all.inspect
  UpcomingChanges.hidden = []
  puts hidden.all.inspect
  schema = DiscourseMcp::OutputSchema
  puts schema::STRING_ARRAY.inspect, schema::OBJECT_ARRAY.inspect, schema::ANY.frozen?, schema::INTEGER_OR_NULL.inspect
  puts schema.object(title: schema::STRING, id: schema::INTEGER, optional: %w[id]).inspect
  puts schema.object.inspect
when 'data'
  issue = GithubIssue.new
  puts issue.engine?, GithubIssue.include?(Onebox::Engine)
  puts issue.compute_body(nil).inspect, issue.compute_body("  <!-- template -->\n  ").inspect
  puts issue.compute_body("Fixes the <!-- note\n-->crash on save.").inspect
  puts issue.compute_body(('word ' * 20) + 'tail').inspect
  lookup = GroupLookup.new([[1, 2], nil, 2, [10, 99]])
  puts [lookup[1], lookup[10], lookup[99], lookup[2]].inspect, Group.queries.inspect
  puts NestedReplies.walk_ancestors(topic_id: 7, start_post_number: 12).inspect
  puts NestedReplies.walk_ancestors(topic_id: 7, start_post_number: 3, limit: 5, exclude_deleted: false,
                                    stop_at_op: true).inspect
  puts DiskSpace.uploads_used_bytes, DiskSpace.uploads_free_bytes, DiskSpace.free('/data'), DiskSpace.percent_free('/')
  puts DiskSpace.used('/var/log')
  Discourse.store.external = true
  puts DiskSpace.uploads_free_bytes.inspect, Discourse::Utils.commands
  puts attempt { DiskSpace.uploads_path }.split(':').first
when 'guard'
  guard = Guard.new
  puts guard.ensure_can_edit!(:own).inspect
  puts attempt { guard.ensure_can_edit!(:other) }
  puts attempt { guard.ensure_can_see!(:secret) }, guard.ensure_can_see!(:post).inspect
  puts guard.ensure_can_flag!(1, 2).inspect, attempt { guard.ensure_can_flag!(1) }
  puts attempt { guard.ensure_can_delete!(:x) }.split(':').first
  puts attempt { guard.frobnicate }.split(':').first
  puts Pbkdf2.hash_password('secret', 'salt', 64_000), Pbkdf2.hash_password('pw', 'na', 1, 'sha1', length: 4)
end
