# Entry point for tests/bc2cpp/mrbbc_discourse_batch14.rb: the pinned validators/unicode_username_allowlist_validator.rb and
# user_password_validator.rb, bot_user.rb, theme_resolver.rb, json_api_kit/path.rb, group_self_membership.rb, unread.rb and
# request_tracker/rate_limiters/health_check.rb (with base.rb), with batch14_fixtures.rb.
#
#   GROUP  one of allowlist, password, bot, theme, path, group, unread, health
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

PwUser = Struct.new(:admin, :email, :username, :name) do
  def admin? = admin
end

class PwRecord
  attr_reader :errors, :user

  def initialize(user, required: true, changed: false, current: nil)
    @user = user
    @required = required
    @changed = changed
    @current = current
    @errors = Errors.new
  end

  def password_validation_required? = @required
  def password_hash_changed? = @changed
  def confirm_password?(value) = value == @current
end

Group = Struct.new(:automatic, :public_admission, :public_exit, :members) do
  def users = self
  def exists?(id:) = members.include?(id)
  def remove(user) = !members.delete(user.id).nil?
end

Member = Struct.new(:id, :staff) do
  def staff? = staff
end

Guardian = Struct.new(:user)

case ARGV[0]
when 'allowlist'
  v = UnicodeUsernameAllowlistValidator.new
  ['', 'abc|def', '/foo/', '/a/i', '[unclosed', '[a-z]'].each do |value|
    puts v.valid_value?(value), v.error_message.to_s.split(' error=').first.inspect
  end
when 'password'
  user = PwUser.new(false, 'sam@x.org', 'samsamsam', 'Sam Saffron')
  values = [nil, 'short', 'samsamsam', 'Sam Saffron', 'sam@x.org', 'password1234', 'aaaaaaaaaa', 'abcdefgh123']
  values.each do |value|
    record = PwRecord.new(user)
    UserPasswordValidator.new.validate_each(record, :password, value)
    puts record.errors.list.inspect
  end
  record = PwRecord.new(user, changed: true, current: 'abcdefgh123')
  UserPasswordValidator.new.validate_each(record, :password, 'abcdefgh123')
  puts record.errors.list.inspect
  record = PwRecord.new(PwUser.new(true, 'a@dev.example', '', ''))
  UserPasswordValidator.new.validate_each(record, :password, 'abcdefghij')
  puts record.errors.list.inspect
  record = PwRecord.new(PwUser.new(false, 'a@dev.example', '', ''))
  UserPasswordValidator.new.validate_each(record, :password, 'abcdefghij')
  puts record.errors.list.inspect
  record = PwRecord.new(user, required: false)
  puts UserPasswordValidator.new.validate_each(record, :password, 'x').inspect, record.errors.list.inspect
when 'bot'
  User.minimum_id = 5
  PluginStoreRow.rows = []
  puts BotUser.new(:ai).next_id
  PluginStoreRow.rows = ['-1500', '-1400']
  puts BotUser.new('ai').next_id
  User.minimum_id = -5000
  puts BotUser.new('other').next_id
  User.minimum_id = nil
  PluginStoreRow.rows = []
  puts BotUser.new('x').next_id, PluginStore::DATA.to_a.inspect
  puts BotUser::FIRST_ID, BotUser::FLOOR_KEY
when 'theme'
  Req = Struct.new(:env, :params, :cookie_jar) do
    def [](key) = params[key]
  end
  Opt = Struct.new(:theme_key_seq, :theme_ids)
  Cur = Struct.new(:user_option)
  Allow = Struct.new(:ids) do
    def allow_themes?(list, include_preview: false) = list.all? { |i| ids.include?(i) || (include_preview && i == 99) }
  end
  run = lambda do |request, guardian, user|
    puts ThemeResolver.resolve_theme_id(request, guardian, user).inspect, request.env.to_a.inspect
  end
  run.call(Req.new({ resolved_theme_id: 3 }, {}, {}), Allow.new([1]), nil)
  run.call(Req.new({}, { preview_theme_id: '99' }, {}), Allow.new([]), nil)
  run.call(Req.new({}, {}, { theme_ids: '2,3|4' }), Allow.new([2, 7]), Cur.new(Opt.new(4, [])))
  run.call(Req.new({}, {}, { theme_ids: '2,3|5' }), Allow.new([2, 7]), Cur.new(Opt.new(4, [])))
  run.call(Req.new({}, {}, {}), Allow.new([5, 7]), Cur.new(Opt.new(1, [5, 6])))
  run.call(Req.new({}, {}, {}), Allow.new([]), Cur.new(Opt.new(1, [])))
  run.call(Req.new({}, {}, {}), Allow.new([7]), nil)
when 'path'
  path = JsonApiKit::Path.for('a.b.c')
  puts path.current, path.last?, path.entered?, path.to_s
  n = path.next
  puts n.current, n.entered?, n.next.current, n.next.last?, n.next.next.inspect
  puts JsonApiKit::Path.for(path).equal?(path), path == JsonApiKit::Path.for('a.b.c'), path == n, path.eql?(JsonApiKit::Path.for('a.b.c'))
  puts path.hash == JsonApiKit::Path.for('a.b.c').hash, path == 'a.b.c'
  puts({ path => 1 }[JsonApiKit::Path.for('a.b.c')].inspect, [path, JsonApiKit::Path.for('a.b.c'), n].uniq.size)
  puts attempt { path.names }.split(':').first
  puts JsonApiKit::Path::SEPARATOR
when 'group'
  group = Group.new(false, true, true, [])
  user = Member.new(5, false)
  guardian = Guardian.new(user)
  puts GroupSelfMembership.join(guardian, group), GroupSelfMembership.join(guardian, group)
  puts GroupSelfMembership.leave(guardian, group), GroupSelfMembership.leave(guardian, group)
  staff = Guardian.new(Member.new(6, true))
  puts GroupSelfMembership.join(staff, group)
  puts RateLimiter::LOG.map { |a| a.inspect }, GroupActionLogger::LOG.inspect
  puts attempt { GroupSelfMembership.join(Guardian.new(nil), group) }
  puts attempt { GroupSelfMembership.join(guardian, Group.new(true, true, true, [])) }
  puts attempt { GroupSelfMembership.join(guardian, Group.new(false, false, true, [])) }
  puts attempt { GroupSelfMembership.leave(guardian, Group.new(false, true, false, [])) }
  puts attempt { GroupSelfMembership.acting_user(guardian) }.split(':').first
when 'unread'
  TU = Struct.new(:last_read_post_number, :notification_level)
  T = Struct.new(:highest_post_number, :highest_staff_post_number)
  W = Struct.new(:whisper) do
    def is_whisperer? = whisper
  end
  [[nil, 2], [3, 0], [3, 1], [3, 2], [12, 3], [3, 3]].each do |read, level|
    u = Unread.new(T.new(10, 14), TU.new(read, level), W.new(false))
    w = Unread.new(T.new(10, 14), TU.new(read, level), W.new(true))
    puts u.unread_posts, w.unread_posts
  end
when 'health'
  Rq = Struct.new(:ip, :path_info)
  status = RequestTracker::RateLimiters::HealthCheck.new(Rq.new('1.2.3.4', '/srv/status'), 'c')
  other = RequestTracker::RateLimiters::HealthCheck.new(Rq.new('5.6.7.8', '/x'), 'c')
  puts status.rate_limit_key, status.rate_limit_globally?, status.active?, other.active?, status.error_code_identifier
end
