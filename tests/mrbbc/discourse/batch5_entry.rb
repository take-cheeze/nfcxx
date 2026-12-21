# Entry point for tests/bc2cpp/mrbbc_discourse_batch5.rb: the pinned json_api_kit/adapters/active_record pagination/direction*,
# pagination/nulls*, with batch5_fixtures.rb.
#
#   GROUP  one of direction, nulls
P = JsonApiKit::Adapters::ActiveRecord::Pagination

def attempt
  yield
rescue StandardError => e
  "#{e.class}: #{e.message}"
end

case ARGV[0]
when 'direction'
  asc = P::Direction.for(:asc)
  desc = P::Direction.for(:desc)
  [asc, desc].each do |d|
    puts d.class.name, d.to_sym.inspect, d.to_sql, d.operator, d.other_way.inspect, d.nulls_first?
  end
  puts asc == P::Direction.for(:asc), asc == desc, asc.eql?(P::Direction.for(:asc)), asc == :asc
  puts asc.hash == P::Direction.for(:asc).hash, asc.hash == desc.hash
  puts({ asc => 1 }[P::Direction.for(:asc)].inspect)
  puts attempt { P::Direction.for(:sideways) }
when 'nulls'
  asc = P::Direction.for(:asc)
  desc = P::Direction.for(:desc)
  [P::Nulls.for(nil, direction: asc), P::Nulls.for(nil, direction: desc), P::Nulls.for(:first, direction: asc),
   P::Nulls.for(:last, direction: desc)].each do |n|
    puts n.class.name, n.expected?, n.placement.inspect, n.to_sql.inspect, n.other_end.inspect, n.trailing?, n.read_first?
  end
  puts attempt { P::Nulls.for(:middle, direction: asc) }
end
