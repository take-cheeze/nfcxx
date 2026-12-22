# Entry point for tests/bc2cpp/mrbbc_discourse_batch12.rb: the pinned discourse_connect_base.rb, has_errors.rb, post_action_result.rb and rake_helpers.rb, with batch12_fixtures.rb.
#
#   GROUP  one of parse, errors, payload, accessors, errors_module, rake
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

class Sso < DiscourseConnectBase
  def self.sso_secret = 'class-secret'
  def self.sso_url = 'https://forum.example/sso'
end

def payload_for(params, secret)
  encoded = Base64.strict_encode64(Rack::Utils.build_query(params))
  "sso=#{CGI.escape(encoded)}&sig=#{DiscourseConnectBase.sign(encoded, secret)}"
end

def show(sso) = DiscourseConnectBase::ACCESSORS.map { |a| [a, sso.public_send(a)] }.reject { |_, v| v.nil? }.map { |a, v| "#{a}=#{v.inspect}" }.join(' ')

case ARGV[0]
when 'parse'
  params = { 'name' => 'Sam Saffron', 'email' => 'sam@x.org', 'admin' => 'true', 'moderator' => 'false', 'failed' => 'maybe',
             'external_id' => '12', 'custom.field_a' => 'one', 'custom.b' => '2', 'unknown' => 'z' }
  sso = Sso.parse(payload_for(params, 'class-secret'))
  puts show(sso), sso.custom_fields.to_a.inspect
  other = Sso.parse(payload_for({ 'nonce' => 'n1' }, 'given'), 'given')
  puts other.nonce, other.sso_secret, other.sso_url
when 'errors'
  puts attempt { DiscourseConnectBase.parse('sso=abc&sig=1') }
  puts attempt { Sso.parse('sso=abc&sig=1', '') }
  puts attempt { Sso.parse('sso=a%21b&sig=1') }.split("\n").first
  puts attempt { Sso.parse(payload_for({ 'nonce' => 'n' }, 'wrong')) }.split("\n").first
  puts DiscourseConnectBase::SignatureError.ancestors.first(3).map(&:to_s).inspect
  puts attempt { DiscourseConnectBase.sso_url }
  puts attempt { DiscourseConnectBase.new.sso_url }
when 'payload'
  sso = Sso.new
  sso.name = 'A B'
  sso.email = 'a@b.c'
  sso.admin = true
  sso.moderator = false
  sso.custom_fields['k'] = 5
  puts sso.to_h.to_a.inspect
  puts sso.unsigned_payload
  puts sso.payload
  puts sso.payload('other')
  puts sso.to_url, sso.to_url('http://h?x=1')
  puts sso.to_json
  puts sso.diagnostics
when 'accessors'
  sso = Sso.new
  DiscourseConnectBase::ACCESSORS.each_with_index { |a, i| sso.public_send("#{a}=", i) if i.even? }
  puts show(sso)
  puts sso.name.inspect, sso.locale.inspect, DiscourseConnectBase.name, sso.class.name
  puts DiscourseConnectBase.nonce_expiry_time, DiscourseConnectBase.used_nonce_expiry_time
  DiscourseConnectBase.nonce_expiry_time = 5
  puts DiscourseConnectBase.nonce_expiry_time, DiscourseConnectBase::BOOLS.size, DiscourseConnectBase::FIXNUMS.inspect
when 'errors_module'
  class Model
    include HasErrors

    attr_reader :valid

    def initialize(valid = true) = @valid = valid
    def valid? = @valid
  end
  result = PostActionResult.new
  puts result.success.inspect, result.success?, result.failed?
  result.success = true
  puts result.success?, result.failed?, result.forbidden.inspect
  result.forbidden = true
  result.not_found = :x
  result.conflict = 1
  puts result.forbidden, result.not_found, result.conflict
  result.add_error('bad')
  result.add_error('bad')
  result.add_error('worse')
  puts result.errors.full_messages.inspect
  good = Model.new
  bad = Model.new(false)
  bad.errors.add(:name, 'is blank')
  bad.errors.add(:base, 'boom')
  puts result.validate_child(good), result.validate_child(bad)
  puts result.errors.full_messages.inspect
  result.add_errors_from(nil)
  result.add_errors_from(StandardError.new('from error'))
  puts result.errors.full_messages.last
  child = Model.new
  begin
    result.rollback_with!(child, :taken, value: 3)
  rescue ActiveRecord::Rollback => e
    puts e.class.name, e.message
  end
  puts child.errors.full_messages.inspect
when 'rake'
  RakeHelpers.print_status_with_label('posts', 3, 12)
  puts
  RakeHelpers.print_status(1, 3)
  puts
  Rails.env = 'test'
  puts RakeHelpers.print_status(1, 3).inspect
  puts RakeHelpers.print_status_with_label('x', 0, 4).inspect
end
