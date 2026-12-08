# Entry point for tests/bc2cpp/mrbbc_discourse_lookup.rb: exercises Discourse::VERSION, TimelineLookup,
# Plugin::Filter/FilterManager, SecondFactor::AuthManagerResult and Onebox::FileTypeFinder from pinned lib/*.rb files.
def show(value)
  case value
  when nil then 'nil'
  when String then "s#{value.bytesize}:#{value}"
  when Integer then "i#{value}"
  when Array then "[#{value.map { |v| show(v) }.join(',')}]"
  when true, false then value.to_s
  else "?#{value.class}"
  end
end

mode = ARGV[0]
case mode
when 'version'
  v = Discourse::VERSION
  puts [v::STRING, v::MAJOR, v::MINOR, v::TINY, v::PRE, v::DEV].map { |x| show(x) }.join(' ')
  begin
    v::PARTS
    puts 'PARTS visible'
  rescue NameError
    puts 'PARTS private'
  end
when 'timeline'
  # ARGV[1]: max_values or '-' for the default; the rest: id:days pairs, or 'x' for a non-Array tuple
  max = ARGV[1]
  tuples = ARGV[2..].map { |t| t == 'x' ? t : t.split(':').map(&:to_i) }
  res = max == '-' ? TimelineLookup.build(tuples) : TimelineLookup.build(tuples, max.to_i)
  puts show(res)
when 'timeline_n'
  # n tuples, days_ago = i / step; max_values ARGV[3]
  n = ARGV[1].to_i
  step = ARGV[2].to_i
  tuples = (0...n).map { |i| [i + 100, i / step] }
  puts show(TimelineLookup.build(tuples, ARGV[3].to_i))
when 'filter'
  Plugin::Filter.register(:title) { |ctx, res| "#{res}-#{ctx}" }
  Plugin::Filter.register(:title) { |ctx, res| res.upcase }
  Plugin::Filter.register(:count) { |_ctx, res| res + 1 }
  puts show(Plugin::Filter.apply(:title, 'ctx', 'base'))
  puts show(Plugin::Filter.apply(:count, nil, 41))
  puts show(Plugin::Filter.apply(:missing, 'ctx', 'unchanged'))
  puts Plugin::Filter.manager.equal?(Plugin::Filter.manager)
  manager = Plugin::FilterManager.new
  puts show(manager.apply(:title, 'ctx', 'own'))
  [proc { |a| a }, proc { |a, b, c| a }, nil].each do |blk|
    begin
      blk ? manager.register(:bad, &blk) : manager.register(:bad)
      puts 'registered'
    rescue ArgumentError => e
      puts "ArgumentError #{e.message}"
    end
  end
  puts show(manager.register(:ok) { |a, b| b * 2 }.size)
  puts show(manager.apply(:ok, 1, 21))
when 'second_factor'
  %i[no_second_factor second_factor_auth_completed second_factor_auth_skipped].each do |status|
    r = SecondFactor::AuthManagerResult.new(status, { 'k' => status.to_s })
    puts [status, r.no_second_factors_enabled?, r.second_factor_auth_completed?, r.second_factor_auth_skipped?,
          r.data['k']].join(' ')
  end
  [:bogus, 'no_second_factor', nil].each do |status|
    begin
      SecondFactor::AuthManagerResult.new(status, nil)
      puts 'accepted'
    rescue ArgumentError => e
      # the message ends with STATUSES.inspect, whose Hash format differs between CRuby 3.3 and 3.4: the text before it,
      # and the status names it lists, are compared
      head, tail = e.message.split(' Allowed statuses: ', 2)
      names = %w[no_second_factor second_factor_auth_completed second_factor_auth_skipped]
      puts "ArgumentError #{head} | #{tail.start_with?('{') && tail.end_with?('}')} #{names.map { |n| tail.include?(n) }.join(',')}"
    end
  end
  begin
    SecondFactor::AuthManagerResult::STATUSES
    puts 'STATUSES visible'
  rescue NameError
    puts 'STATUSES private'
  end
when 'file_type'
  ARGV[1..].each { |name| puts "#{name} => #{show(Onebox::FileTypeFinder.from_file_name(name))}" }
end
