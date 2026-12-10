# Entry point for tests/bc2cpp/mrbbc_discourse_site_more.rb: the pinned JsonApiKit request contracts, inputs and
# families, declarations/relationship/to_one.rb, default_sorts.rb, discourse_id.rb, discourse_lograge.rb,
# tag_localization_creator.rb, vendored_assets.rb, flag_query.rb, smtp_provider_overrides.rb,
# dsa/appeal_instructions.rb, markdown_endpoint/vary_middleware.rb, sidekiq/suppress_user_email_errors.rb,
# gc_stat_instrumenter.rb and request_tracker/rate_limiters/user.rb, with the fixtures of site_more_fixtures.rb.
#
#   GROUP   one of kit, site, rack
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

# NoMethodError and ArgumentError wording differs between mruby and CRuby, so these print only the class.
def failure
  yield
rescue StandardError => e
  e.class
end

class FilterPath
  attr_reader :name

  def initialize(name, local) = (@name, @local = name, local)
  def local? = @local
end

class Topic; end
class Post; end

case ARGV[0]
when 'kit'
  kit = JsonApiKit::Request
  { kit::Contract::Collection => %i[fields? including? sorting? filtering? paging?],
    kit::Contract::Individual => %i[fields? including? filtering?],
    kit::Contract::Relationship => %i[fields? sorting? filtering? paging?],
    kit::Contract::RelatedResource => %i[fields? including? filtering?],
    kit::Contract::ToOneRelationship => %i[fields? filtering?] }.each do |contract, asks|
    obj = contract.new
    puts "#{contract} < #{contract.superclass}: #{asks.map { |m| obj.public_send(m) }.inspect} " \
         "#{(%i[fields? including? sorting? filtering? paging?] - asks).map { |m| obj.respond_to?(m) }.inspect}"
  end
  individual = kit::Contract::Individual.new
  individual.check(FilterPath.new('author.name', false))
  individual.check(FilterPath.new('title', true))
  individual.check(FilterPath.new('body', true))
  puts individual.errors.to_a.inspect
  relation = kit::Contract::Relationship.new
  relation.check(FilterPath.new('title', true))
  puts relation.errors.to_a.inspect

  sorts = JsonApiKit::DefaultSorts.new(%w[v1 v2])
  [kit::Input::Individual, kit::Input::RelatedResource, kit::Input::ToOneRelationship].each do |input|
    puts input.new({ 'fields' => 'a' }, resource: Topic.new, default_sorts: sorts).describe.inspect
  end
  [{ 'page' => 1 }, { 'sort' => '-id' }].each do |params|
    [kit::Input::Collection, kit::Input::Relationship].each do |input|
      puts "#{input} < #{input.superclass}: #{input.new(params, resource: Topic.new, default_sorts: sorts).describe.inspect}"
    end
  end
  puts kit::Input::Collection.new({}, resource: Post.new, default_sorts: sorts).describe.inspect
  puts failure { kit::Input::Individual.new({}, resource: 1, default_sorts: sorts).contract_class }
  puts JsonApiKit::DefaultSorts::History.built.inspect
  puts failure { sorts.changes }

  other = kit::Family::Other.new(glossary: :g, resource: :r)
  puts [other.declared_value(%w[a b], [:sort]), other.declared_value(nil, []), kit::Family::Other.superclass].inspect
  puts [kit::Collection.superclass, kit::Collection.new({ id: 3 }).params, kit::Individual.new({ id: 7 }).id,
        kit::Individual.new({}).id].inspect

  to_one = JsonApiKit::Declarations::Relationship::ToOne.new(:author)
  linkage = to_one.linkage(%i[u1 u2], filtering: { active: true })
  puts [to_one.name, linkage.class, linkage.records, linkage.filtering, to_one.linkage([]).filtering,
        to_one.related_document, to_one.linkage_document, to_one.class.superclass].inspect
when 'site'
  [nil, '', 'https://id.example.org'].each do |url|
    SiteSetting.discourse_id_provider_url = url
    puts DiscourseId.provider_url
  end
  puts DiscourseId::DEFAULT_PROVIDER_URL

  [[false, 'appeals@example.com'], [true, nil], [true, ''], [true, 'appeals@example.com']].each do |enabled, email|
    SiteSetting.dsa_reporting_enabled = enabled
    SiteSetting.dsa_moderation_appeal_email = email
    puts Dsa::AppealInstructions.message_options.inspect
  end

  %w[smtp.office365.com smtp-mail.outlook.com smtp.azurecomm.net smtp.example.com].each do |host|
    puts "#{host} => #{SmtpProviderOverrides.authentication_override(host)}"
  end

  puts VendoredAssets.path('pdfjs/pdf.min.mjs')
  puts VendoredAssets::DIRECTORY

  puts FlagQuery.plugin_post_custom_fields.inspect
  FlagQuery.register_plugin_post_custom_field(:spam_score, :akismet)
  FlagQuery.register_plugin_post_custom_field('reviewer', :ai)
  FlagQuery.register_plugin_post_custom_field(:spam_score, :other)
  puts FlagQuery.plugin_post_custom_fields.inspect

  puts DiscourseLograge.enabled?
  puts DiscourseLograge.custom_payload(ip: '10.0.0.1', username: nil).inspect
  puts DiscourseLograge.custom_payload(ip: '10.0.0.2', username: 'sam', topic_id: 5, post: nil, user_id: 1).inspect
  puts failure { DiscourseLograge.custom_payload(ip: '10.0.0.3') }

  puts TagLocalizationCreator.create(tag: :rails, locale: 'ja', name: 'reeru', user: :admin)
  puts TagLocalizationCreator.create(tag: :ruby, locale: 'fr', name: 'rubis', description: 'gemme', user: :mod)
  puts attempt { TagLocalizationCreator.create(tag: nil, locale: 'de', name: 'x', user: :admin) }
  puts attempt { TagLocalizationCreator.create(tag: :go, locale: 'de', name: 'x', user: :anon) }
  puts Guardian.checked.inspect
when 'rack'
  app = ->(env) { [200, env.fetch(:headers), ['ok']] }
  vary = MarkdownEndpoint::VaryMiddleware.new(app)
  key = RequestConstraint::VARY_ACCEPT_ENV_KEY
  [{ headers: { 'Vary' => 'Cookie' } }, { headers: { 'vary' => 'Accept-Encoding, , accept' }, key => true },
   { headers: { 'Vary' => 'Cookie' }, key => true }, { headers: {}, key => true },
   { headers: { 'VARY' => nil, 'X' => '1' }, key => 1 }].each do |env|
    given = env[:headers]
    status, headers, body = vary.call(env)
    puts [status, headers, body, headers.equal?(given)].inspect
  end

  suppress = Sidekiq::SuppressUserEmailErrors.new
  puts suppress.call(Jobs::UserEmail.new, {}, 'default') { :ran }
  [[Jobs::UserEmail.new, { 'retry_count' => 0 }], [Jobs::UserEmail.new, { 'retry_count' => 2 }],
   [Jobs::UserEmail.new, { 'retry_count' => 3 }], [Jobs::UserEmail.new, {}], [Jobs::Other.new, { 'retry_count' => 0 }]].each do |worker, job|
    suppress.call(worker, job, 'low') { raise ArgumentError, "boom #{job['retry_count'].inspect}" }
  rescue StandardError => e
    puts [e.class, e.message, e.respond_to?(:wrapped) ? e.wrapped.class : nil].inspect
  end

  ran = []
  puts GCStatInstrumenter.instrument { ran << :work }.inspect
  puts ran.inspect

  limiter = RequestTracker::RateLimiters::User
  [nil, {}, { user_id: 4 }, { user_id: 4, trust_level: 1 }, { user_id: 4, trust_level: 2 }, { user_id: 9, trust_level: 4 }].each do |cookie|
    user = limiter.new(:request, cookie)
    puts [user.active?.inspect, user.rate_limit_globally?, cookie && cookie[:user_id] ? user.rate_limit_key : nil].inspect
  end
  puts limiter.superclass
end
