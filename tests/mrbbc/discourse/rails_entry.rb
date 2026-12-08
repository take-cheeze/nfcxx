# Entry point for tests/bc2cpp/mrbbc_discourse_rails.rb: the pinned lib/image_sizer.rb and lib/slug.rb, with the ActiveSupport
# stand-in (active_support_prelude.rb) and the SiteSetting/I18n/Emoji/CGI fixtures (rails_fixtures.rb).
#
#   image resize|crop SITE_MAX_W SITE_MAX_H WIDTH HEIGHT [OPT_MAX_W OPT_MAX_H]   values: nil, s:TEXT, f:FLOAT or an Integer
#   slug SETTING LOCALE TEXT [DEFAULT [MAX_LENGTH [METHOD]]]                       SETTING/METHOD: a name or nil; '-' omits
#   prelude TEXT...                                                                the stand-in's own methods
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
  when Array then "[#{v.map { |x| show(x) }.join(',')}]"
  when Hash then "{#{v.map { |k, x| "#{show(k)}=>#{show(x)}" }.join(',')}}"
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
end
