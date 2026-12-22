# Entry point for tests/bc2cpp/mrbbc_discourse_batch11.rb: the pinned plugin/metadata.rb and auth/result.rb, with batch11_fixtures.rb.
#
#   GROUP  one of parse, accessors, constants, session, apply, hash
case ARGV[0]
when 'parse'
  text = "# name: my plugin\n# about: Does things: lots\n# version: 1.2\n# authors: A, B\n# meta_topic_id: 42\n# gemfile: true\n# label: x\n# unknown: ignored\n\nrequire 'x'\n# name: later\n"
  m = Plugin::Metadata.parse(text)
  puts m.name, m.about, m.version, m.authors, m.meta_topic_id.inspect, m.gemfile.inspect, m.label, m.url.inspect, m.official?
  puts Plugin::Metadata.parse("# name: discourse-solved\n").official?
  puts Plugin::Metadata.parse("# meta_topic_id: nope\n# gemfile: no\n").meta_topic_id.inspect
  puts Plugin::Metadata.parse("# gemfile: no\n").gemfile.inspect
  puts Plugin::Metadata.parse("# name: #{'n' * 100}\n# url: u\n").name.size
  puts Plugin::Metadata.parse("code first\n# name: z\n").name.inspect
  puts Plugin::Metadata.parse("# contact emails: a@b.c\n# required version: 2.7\n").contact_emails
when 'accessors'
  one = Plugin::Metadata.new
  puts one.parse_line('   '), one.parse_line('# version: 9'), one.parse_line('not a comment'), one.version
  one.name = 'n'
  one.url = 'u'
  one.meta_topic_id = '7'
  puts one.name, one.url, one.meta_topic_id.inspect, one.about.inspect, one.required_version.inspect
  puts one.respond_to?(:name), one.respond_to?(:gemfile=)
  puts Plugin::Metadata.name, one.class.name
  puts [one, Plugin::Metadata.new].map(&:name).inspect
when 'constants'
  puts Plugin::Metadata::FIELDS.size, Plugin::Metadata::FIELDS.first.inspect
  puts Plugin::Metadata::MAX_FIELD_LENGTHS.size, Plugin::Metadata::MAX_FIELD_LENGTHS[:label]
  puts Plugin::Metadata::OFFICIAL_PLUGINS.size
when 'session'
  r = Auth::Result.new
  r.username = 'sam'
  r.name = 'Sam'
  r.email = 'Sam@X.org'
  r.email_valid = 1 == 1
  r.extra_data = { provider: 'oidc' }
  puts r.email, r.failed?, r.email_valid.inspect
  puts r[:username].inspect, r['name'].inspect, r[:nope].inspect
  data = r.session_data
  puts data.to_a.map { |k, v| [k, v.is_a?(Hash) ? v.to_a.to_s : v.to_s] }.inspect
  back = Auth::Result.from_session_data({ 'email' => 'B@Y.org', 'username' => 'bee', :name => 'Bee' }, user: :someone)
  puts back.user.inspect, back.username, back.name, back.email, back.authenticator_name.inspect
  begin
    r.email_valid = 'yes'
  rescue ArgumentError => e
    puts e.message
  end
  r.email_valid = nil
  puts r.email_valid.inspect
when 'apply'
  r = Auth::Result.new
  user = FakeUser.new
  r.user = user
  r.username = 'newname'
  r.name = 'New Name'
  r.email = 'New@x.org'
  r.email_valid = true
  puts r.apply_user_attributes!, user.username, user.email, user.name
  SiteSetting.set(:username, true)
  SiteSetting.set(:name, true)
  puts r.apply_user_attributes!, user.username, user.name
  user.new_record = true
  r.username = 'other'
  puts r.apply_user_attributes!, user.username
  r.authenticator_name = 'oidc'
  r.associated_groups = [{ name: 'g1', id: 1 }, { name: 'g2', id: 2 }, { name: 'g1', id: 1 }]
  r.extra_data = { provider: 'oidc' }
  r.user_field_values = { 3 => 'x' }
  AssociatedGroup.failures = 2
  r.apply_associated_attributes!
  AssociatedGroup::LOG.each { |line| puts line.inspect }
  puts user.updated.inspect, user.custom_fields.to_a.inspect, user.saved.inspect, Group::LOG.inspect
when 'hash'
  r = Auth::Result.new
  r.requires_invite = true
  puts r.to_client_hash.to_a.inspect
  r = Auth::Result.new
  r.omniauth_disallow_totp = 1
  r.email = 'A@b.c'
  puts r.to_client_hash.to_a.inspect
  r = Auth::Result.new
  r.user = FakeUser.new
  r.authenticated = true
  r.destination_url = '/latest'
  puts r.to_client_hash.to_a.inspect
  r.user.suspended = true
  puts r.to_client_hash.to_a.inspect
  SiteSetting.set(:names, true)
  SiteSetting.set(:suggest_email, true)
  SiteSetting.set(:suggest_name, true)
  r = Auth::Result.new
  r.email = 'staged@x.org'
  r.email_valid = true
  puts r.to_client_hash.to_a.inspect
  r = Auth::Result.new
  r.username = 'u u'
  r.name = 'N'
  r.destination_url = '/d'
  puts r.to_client_hash.to_a.inspect
  puts r.can_edit_name, r.can_edit_username
end
