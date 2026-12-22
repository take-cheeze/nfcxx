# Entry point for tests/bc2cpp/mrbbc_discourse_batch10.rb: the pinned final_destination/connector.rb, topic_retriever.rb,
# json_api_kit/version_change/declarations.rb and json_api_kit/resource.rb, with batch10_fixtures.rb.
#
#   GROUP  one of connector, retriever, declarations, resource
def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

class Posts < JsonApiKit::Resource
  def self.related_resource(name) = name == :author ? Authors : Posts
end

class Authors < JsonApiKit::Resource
  def self.related_resource(name) = Posts
end

case ARGV[0]
when 'connector'
  c = FinalDestination::Connector
  token = c.encode('example.com', ['1.2.3.4', '::1', '10.0.0.1'])
  puts token, c.token?(token), c.token?('example.com'), c.token?(nil), c.token?(5)
  puts c.addresses(token).inspect
  puts c.addresses('a|b|9.9.9.9.final-destination.invalid').inspect
  ips = ['1.2.3.4', '::1', '10.0.0.1']
  [2, 10, :ipv6, 'ipv6', :INET6, 'AF_INET6', :ipv4, 'INET', nil, :other].each do |family|
    puts c.addresses_for_family(ips, family).inspect
  end
  puts c::TOKEN_SUFFIX
when 'retriever'
  redis = Discourse.redis
  puts TopicRetriever.new('https://bad.host/x').retrieve.inspect, TopicEmbed::LOG.size, redis.log.size
  TopicRetriever.new(' https://ok.host/a ').retrieve
  puts TopicEmbed::LOG.inspect, redis.log.inspect
  puts TopicRetriever.new('https://ok.host/b').retrieve.inspect, TopicEmbed::LOG.size
  redis.clear
  puts TopicRetriever.new('https://ok.host/known').retrieve.inspect, TopicEmbed::LOG.size
  SiteSetting.set(:contact, 'Contact')
  TopicRetriever.new('https://ok.host/c', no_throttle: true).retrieve
  SiteSetting.set(:embed_by, 'Embed')
  TopicRetriever.new('https://ok.host/d', { no_throttle: true }).retrieve
  puts TopicEmbed::LOG.inspect, redis.log.size
when 'declarations'
  d = JsonApiKit::VersionChange::Declarations.new('posts')
  d.changed_default_sort(from: '-created_at')
  d.removed_filter(:old) { |n| n * 21 }
  d.removed_filter(:plain)
  d.removed_sort(:rank, direction: :asc)
  d.renamed_attribute(from: :a, to: :b)
  d.merged_attributes(from: %i[x y], to: :z)
  d.split_attribute(from: :n, to: %i[first last])
  d.renamed_sort(from: :s1, to: :s2)
  d.renamed_filter(from: :f1, to: :f2)
  d.renamed_relationship(from: :r1, to: :r2)
  puts d.default_sorts.map(&:values).inspect
  puts d.removed_filters.map { |f| [f.type, f.name] }.inspect
  puts d.removed_sorts.size
  d.transformations.each { |t| puts t.inspect }
  puts d.respond_to?(:type)
when 'resource'
  posts = Posts.new(guardian: :admin)
  puts posts.guardian.inspect, posts.edition
  author = posts.related_resource(:author)
  puts author.class.name, author.guardian.inspect, author.edition
  puts posts.related_resource(:self).equal?(posts)
  puts posts.resource_for(Authors).equal?(author)
  puts author.related_resource(:x).equal?(posts)
  other = Posts.new(guardian: :anon, edition: 'v2')
  puts other.edition, other.related_resource(:author).edition, other.related_resource(:author).equal?(author)
  puts JsonApiKit::Resource::UnknownRelationship.superclass.name, JsonApiKit::Resource::UnknownRelationship.superclass.superclass.name
  puts attempt { raise JsonApiKit::Resource::UnreadableAttribute, 'nope' }
  begin
    raise JsonApiKit::Resource::UnknownRelationship, 'missing'
  rescue KeyError => e
    puts e.class.name
  end
  puts Posts.include?(JsonApiKit::Paging)
end
