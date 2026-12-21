# Entry point for tests/bc2cpp/mrbbc_discourse_misc.rb: the pinned json_api_kit/page/limits.rb, json_api_kit/bad_parameter.rb,
# validators/objects_setting_validator.rb, second_factor/actions/confirm_email.rb, middleware/missing_avatars.rb and
# disk_cache_eviction.rb, with the fixtures of misc_fixtures.rb.
#
#   GROUP   one of limits, bad, objects, confirm, avatars, evict; ROOT  a scratch directory the driver prepared (public/, cache/)
$misc_root = ARGV[1]

def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

def show(triple)
  puts triple[0], triple[1].to_a.inspect, triple[2].inspect
end

case ARGV[0]
when 'limits'
  limits = JsonApiKit::Page::Limits.new
  puts limits.max, limits.size, limits.size(7)
  small = JsonApiKit::Page::Limits.new(max: 10)
  puts small.max, small.size, small.size(3)
  custom = JsonApiKit::Page::Limits.new(max: 50, default: 40)
  puts custom.max, custom.size, custom.size(1)
  puts attempt { JsonApiKit::Page::Limits.new(max: 0) }
  puts attempt { JsonApiKit::Page::Limits.new(max: 5, default: 6) }
  puts attempt { JsonApiKit::Page::Limits.new(max: 5, default: 0) }
  puts JsonApiKit::Page::Limits::OutOfRange.ancestors.first(2).inspect
when 'bad'
  class Pair < JsonApiKit::BadParameter
    def initialize(names, parameter: nil)
      @names = names
      super("#{names.join(' and ')} clash", parameter:)
    end

    private

    def arguments = [@names]
  end
  plain = Pair.new(%w[a b])
  puts plain.message, plain.status, plain.source.to_a.inspect, plain.detail, plain.title
  at = plain.at('sort')
  puts at.class, at.message, at.source.to_a.inspect, at.status
  puts plain.source.to_a.inspect
  puts attempt { raise Pair.new(%w[x y], parameter: 'page') }
  puts JsonApiKit::BadParameter.new('plain', parameter: 'filter').source.to_a.inspect
when 'objects'
  validator = ObjectsSettingValidator.new(schema: %w[id name])
  ['[{"id":1,"name":"a"}]', '[{"id":1}, {"name":"b"}]', '{"id":1}', 'null', '[', '[]'].each do |value|
    puts validator.valid_value?(value), validator.error_message.inspect
  end
  puts validator.valid_value?([{ 'id' => 1, 'name' => 'z' }]), validator.error_message.inspect
  puts validator.valid_value?(nil), validator.error_message.inspect
  puts ObjectsSettingValidator.new.error_message.inspect
when 'confirm'
  action = SecondFactor::Actions::ConfirmEmail.new(nil, nil)
  puts action.no_second_factors_enabled!({}).inspect
  puts action.second_factor_auth_completed!({}).inspect
  result = action.second_factor_auth_required!({ token: 'abc' })
  puts result[:callback_params].to_a.inspect, result[:redirect_url]
  user = SecondFactor::Actions::ConfirmEmail.new(nil, 'sam')
  out = user.second_factor_auth_required!({ token: 'xyz' })
  puts out[:callback_params].to_a.inspect, out[:redirect_url]
  puts user.second_factor_auth_required!({}).fetch(:callback_params).to_a.inspect
when 'avatars'
  root = $misc_root
  app = lambda { |env| [200, { 'X' => 'app' }, ["app #{env['REQUEST_PATH']}"]] }
  middleware = Middleware::MissingAvatars.new(app)
  show(middleware.call({ 'REQUEST_PATH' => '/uploads/default/avatars/1/a.png' }))
  show(middleware.call({ 'REQUEST_PATH' => '/uploads/default/original/a.png' }))
  show(middleware.call({}))
  File.write("#{root}/public/uploads/default/avatars/2.png", 'present')
  show(middleware.call({ 'REQUEST_PATH' => '/uploads/default/avatars/2.png' }))
when 'evict'
  root = $misc_root
  dir = "#{root}/cache"
  puts DiskCacheEviction.evict(dir: dir, max_entries: 10, evict_count: 2).inspect
  puts Dir.glob("#{dir}/*").map { |p| File.basename(p) }.sort.inspect
  DiskCacheEviction.evict(dir: dir, max_entries: 3, evict_count: 2)
  puts Dir.glob("#{dir}/*").map { |p| File.basename(p) }.sort.inspect
  puts DiskCacheEviction.evict(dir: dir, max_entries: 3, evict_count: 2).inspect
end
