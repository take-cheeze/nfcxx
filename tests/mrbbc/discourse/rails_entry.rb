# Entry point for tests/bc2cpp/mrbbc_discourse_rails.rb: the pinned lib/image_sizer.rb, lib/slug.rb, lib/enum.rb,
# lib/notification_levels.rb and lib/trust_level.rb, with the ActiveSupport stand-in (active_support_prelude.rb) and the
# SiteSetting/I18n/Emoji/CGI fixtures (rails_fixtures.rb).
#
#   image resize|crop SITE_MAX_W SITE_MAX_H WIDTH HEIGHT [OPT_MAX_W OPT_MAX_H]   values: nil, s:TEXT, f:FLOAT or an Integer
#   slug SETTING LOCALE TEXT [DEFAULT [MAX_LENGTH [METHOD]]]                       SETTING/METHOD: a name or nil; '-' omits
#   prelude TEXT...                                                                the stand-in's own methods
#   enum                                                                           Enum, NotificationLevels and TrustLevel
def value(arg)
  return nil if arg == 'nil'
  return arg[2..] if arg.start_with?('s:')
  return arg[2..].to_f if arg.start_with?('f:')

  arg.to_i
end

def show(v)
  case v
  when nil then 'nil'
  when true, false then v.to_s
  when Integer then "i#{v}"
  when Float then "f#{v}"
  when String then "s#{v.bytesize}:#{v}"
  when Symbol then "y#{v}"
  when Range then "#{show(v.begin)}..#{show(v.end)}"
  when Array then "[#{v.map { |x| show(x) }.join(',')}]"
  when Hash then "#{v.class == Hash ? '' : v.class}{#{v.map { |k, x| "#{show(k)}=>#{show(x)}" }.join(',')}}"
  else "?#{v.class}"
  end
end

case ARGV[0]
when 'image'
  SiteSetting.set(:max_image_width, value(ARGV[2]))
  SiteSetting.set(:max_image_height, value(ARGV[3]))
  opts = {}
  opts[:max_width] = value(ARGV[6]) if ARGV[6] && ARGV[6] != '-'
  opts[:max_height] = value(ARGV[7]) if ARGV[7] && ARGV[7] != '-'
  w = value(ARGV[4])
  h = value(ARGV[5])
  r = ARGV[1] == 'crop' ? ImageSizer.crop(w, h, opts) : ImageSizer.resize(w, h, opts)
  puts show(r)
when 'slug'
  SiteSetting.set(:slug_generation_method, ARGV[1] == 'nil' ? nil : ARGV[1])
  SiteSetting.set(:default_locale, ARGV[2])
  text = ARGV[3] == '-nil' ? nil : ARGV[3]
  args = [text]
  args << ARGV[4] if ARGV[4] && ARGV[4] != '-'
  args << ARGV[5].to_i if ARGV[5] && ARGV[5] != '-'
  r =
    if ARGV[6] && ARGV[6] != '-'
      method = ARGV[6] == 'nil' ? nil : ARGV[6].to_sym
      default = ARGV[4] && ARGV[4] != '-' ? ARGV[4] : 'topic'
      max_length = ARGV[5] && ARGV[5] != '-' ? ARGV[5].to_i : Slug::MAX_LENGTH
      Slug.for(text, default, max_length, method: method)
    else
      Slug.for(*args)
    end
  puts "#{show(r)} locales=#{show(I18n.locales_used)}"
when 'prelude'
  ARGV[1..].each do |t|
    # truncate counts characters in CRuby and bytes natively (String#length is byte-based, as the pinned mruby's is), so
    # it is called on ASCII text only; Slug truncates only the ASCII its generators make
    cut = t.ascii_only? ? [show(t.truncate(6)), show(t.truncate(8, omission: '~', separator: ' '))] : ['-', '-']
    puts [t.blank?, t.present?, show(t.presence), show(t.parameterize), *cut, show(CGI.escape(t))].join(' ')
  end
  puts [nil.blank?, false.blank?, true.blank?, 0.blank?, 1.5.blank?, :"".blank?, :a.blank?, [].blank?, [nil].blank?,
        {}.blank?, { a: 1 }.blank?].join(' ')
  puts [show(nil.presence), show(0.presence), show([].presence), show([1].presence), show({}.presence)].join(' ')
  a = [1, 2, { start: 0 }]
  o = a.extract_options!
  puts "#{show(o)} #{show(a)} #{show([1, 2].extract_options!)} #{show([].extract_options!)}"
when 'enum'
  # a user of TrustLevel.calculate: the attributes it reads
  user_class = Class.new do
    attr_reader :manual_locked_trust_level, :group_granted_trust_level, :invited_user

    def initialize(manual, group, invited)
      @manual_locked_trust_level = manual
      @group_granted_trust_level = group
      @invited_user = invited
    end
  end
  invite_class = Class.new do
    attr_reader :redeemed_at

    def initialize(at) = @redeemed_at = at
  end

  fruits = Enum.new(:apple, :orange, :kiwi)
  enums = [fruits, Enum.new(:apple, :b, :c, start: 0), Enum.new(apple: 1, orange: 2, kiwi: 3), Enum.new(apple: 5, pear: 5),
           Enum.new, Enum.new(:one, start: 7)]
  enums.each do |e|
    puts [show(e), e.size, show(e[:apple]), show(e[1]), show(e[5]), show(e[:nope]), show(e[99]), e.valid?(:apple),
          e.valid?(1), e.is_a?(Hash), e.empty?].join(' ')
  end
  puts [show(fruits.only(:apple, :kiwi, :zz)), show(fruits.only), show(fruits.except(:orange)),
        show(fruits.except(:apple, :orange, :kiwi)), show(fruits)].join(' ')
  liked = Enum.new(like: 2)
  merged = liked.merge(fruits)
  liked.merge!(spam: 7, like: 3)
  puts [show(merged), show(liked), show(fruits.keys), show(fruits.values), show(fruits.key(2)), show(fruits.fetch(:kiwi)),
        fruits == { apple: 1, orange: 2, kiwi: 3 }, { apple: 1, orange: 2, kiwi: 3 } == fruits, Enum.superclass == Hash,
        show(fruits.map { |k, v| "#{k}=#{v}" }), show(fruits.select { |_, v| v.odd? }), show(fruits.dup), show(fruits.to_a)].join(' ')
  copy = fruits.dup
  copy[:fig] = 4
  copy.delete(:apple)
  puts "#{show(copy)} #{show(copy[:fig])} #{show(copy[4])} #{show(fruits)}"

  levels = NotificationLevels.all
  topic = NotificationLevels.topic_levels
  puts [show(levels), show(levels[:normal]), show(levels[:regular]), show(levels[1]), show(levels[4]),
        show(topic[:watching_first_post]), show(topic[4]), NotificationLevels.all.equal?(levels)].join(' ')

  puts [show(TrustLevel.levels), show(TrustLevel.levels[:leader]), show(TrustLevel.levels[2]), TrustLevel.levels.equal?(TrustLevel.levels),
        show(TrustLevel[3]), TrustLevel.valid?(0), TrustLevel.valid?(5), TrustLevel.valid?(-1), TrustLevel.valid?(2.5),
        TrustLevel.compare(nil, 0), TrustLevel.compare(nil, 1), TrustLevel.compare(3, 2), show(TrustLevel.valid_range),
        TrustLevel.name(0), TrustLevel.name(4), TrustLevel.name(9)].join(' ')
  [-1, 5, nil, :leader].each do |bad|
    TrustLevel[bad]
    puts 'no error'
  rescue InvalidTrustLevel => e
    puts "#{e.class} #{e.message} #{e.is_a?(StandardError)}"
  end
  [[nil, nil, nil], [3, 1, nil], [0, 4, nil], [nil, 2, invite_class.new(nil)], [nil, nil, invite_class.new(17)],
   [nil, 0, invite_class.new(17)]].each do |manual, group, invited|
    puts show(TrustLevel.calculate(user_class.new(manual, group, invited)))
  end
  SiteSetting.set(:default_trust_level, 2)
  SiteSetting.set(:default_invitee_trust_level, 3)
  puts [show(TrustLevel.calculate(user_class.new(nil, nil, nil))), show(TrustLevel.calculate(user_class.new(nil, 1, invite_class.new(1)))),
        show(TrustLevel.calculate(user_class.new(1, 4, nil)))].join(' ')
end
