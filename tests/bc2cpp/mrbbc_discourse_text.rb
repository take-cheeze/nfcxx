#!/usr/bin/env ruby
# Pinned Discourse lib/text_cleaner.rb (tests/mrbbc/discourse/upstream, checked against manifest.json) compiled whole and
# unchanged through mrbbc: title_options, clean_title, clean, normalize_whitespaces, downcase, upcase and capitalize, the
# class variable holding the Regexp.new(..., Regexp::IGNORECASE) of Unicode spaces included. The CRuby reference requires
# the same file. SiteSetting is the explicit configuration fixture of tests/mrbbc/discourse/text_entry.rb, which also writes
# a typed, length-prefixed result. Each case runs in three value layouts with default and stress GC.
#
# The default locale "tr_TR" makes title_options pass case_option: :turkic, so downcase(:turkic), upcase(:turkic) and
# capitalize(:turkic) run (mrbbc_str_case_opts). Without an option the runtime's case mappings are ASCII-only (the pinned
# mruby's); with one, a non-ASCII character other than U+0130, U+0131 and the caseless blocks raises NotImplementedError,
# which is checked natively below. The inputs therefore change case only in ASCII letters and in U+0130/U+0131.
require 'digest'
require 'json'
require 'open3'
require 'rbconfig'
require 'tmpdir'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'

root = File.expand_path('../..', __dir__)
fixtures = File.join(root, 'tests/mrbbc/discourse')
upstream = File.join(fixtures, 'upstream')
manifest = JSON.parse(File.read(File.join(upstream, 'manifest.json')))
raise 'Discourse fixture pin is stale' unless manifest.fetch('pin') == File.read(File.join(root, 'worlds/discourse/PIN')).strip
cleaner = File.join(upstream, 'text_cleaner.rb')
raise 'text_cleaner snapshot changed' unless
  Digest::SHA256.file(cleaner).hexdigest == manifest.fetch('files').fetch('text_cleaner.rb')
if ENV['DISCOURSE_CHECKOUT']
  actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', 'text_cleaner.rb')
  raise 'upstream differs: text_cleaner.rb' unless File.binread(actual) == File.binread(cleaner)
end
entry = File.join(fixtures, 'text_entry.rb')

titles = ['HELLO WORLD!!!! what????  ', 'hello   world ...', "hello\u00a0world\u200b.", "abc\xff  def", '', '   ',
          '!!!', '???', 'Hello.', 'hello...', 'a.', '...', 'hi  !', 'hi ?  ', 'hi!!  ?? ', 'ALL CAPS TITLE',
          'ALL CAPS TITLE 123!!', 'iPhone release notes', 'word', 'x', "\u65e5\u672c\u8a9e\u306e\u30bf\u30a4\u30c8\u30eb!!",
          "emoji \u{1f389} party!!!", "\u3000full width space", "tab\tseparated  title", "line\nbreak",
          "mixed\u2028separators\u2029here", "zero\u200bwidth\u200b", "thin\u2009space\u202fnarrow", "ideographic\u3000space",
          'version 2.0.', 'what?!', 'trailing period. ', 'many.... periods....', 'SHOUT!!! ok', '12345', 'a  b   c',
          "na\u00efve \u00e9l\u00e8ve.", 'iiii', 'IIII', 'i love it', 'It is OK']
turkish = ['ISTANBUL IS BIG!!', 'istanbul is big', "\u0131stanbul", "\u0130zmir", 'IIII', 'i i i', 'iyi gunler',
           "\u0130Y\u0130 AKSAMLAR", 'Quiet title...', "kitap\u200b okumak", '', 'TITLE?? ']
cases = []
titles.each { |t| cases << ['title', '101', 'en', t] }
titles.first(12).each { |t| cases << ['title', '000', 'en', t] }
['HELLO THERE!!', 'hello there!!', 'Hello  ?'].each do |t|
  %w[100 110 111 001 011].each { |flags| cases << ['title', flags, 'en', t] }
end
turkish.each { |t| cases << ['title', '101', 'tr_TR', t] }
['ISTANBUL!!', "\u0130STANBUL", 'istanbul'].each { |t| cases << ['title', '111', 'tr_TR', t] }
[['HELLO!!!', '!U'], ['HELLO!!!', 'U'], ['wow???', '?'], ['wow???', ''], ['hey you.', 'CP'], ['hey  you  !', 'IS'],
 ["  spaced\u00a0out  ", 'W'], ["  spaced\u00a0out  ", ''], ["z\u200bw", 'Z'], ["z\u200bw", ''], ['ISTANBUL', 'Ut'],
 ['istanbul', 'Ct'], ['izmir is', 'CtU'], ["\u0130\u0130", 'Ut'], ['bad.', 'P'], ["a\xc3\x28b", ''],
 ["\xe2\x82 x \xff!!", '!W']].each do |text, letters|
  cases << ['clean', '000', 'en', text, letters]
end
[%w[000 en], %w[101 en], %w[111 en], %w[100 en], %w[101 tr_TR], %w[011 tr_TR]].each do |flags, locale|
  cases << ['options', flags, locale, '']
end
['~', '', 'a b', "a\u00a0b\u1680c\u180ed\u2000e\u200af\u2028g\u2029h\u202fi\u205fj\u3000k", "\u2001\u2001", "a\u200bb"].each do |t|
  cases << ['normalize', '000', 'en', t]
end

checks = 0
Dir.mktmpdir('mrbbc-discourse-text') do |dir|
  reference = File.join(dir, 'text-reference.rb')
  File.write(reference, "require #{cleaner.dump}\n#{File.read(entry)}")
  expected = cases.map do |args|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8', 'LC_ALL' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    raise "reference mode unknown for #{args.inspect}" if out == 'unknown mode'
    out.b
  end
  program = File.join(dir, 'text-native.rb')
  File.write(program, "#{File.read(cleaner)}\n#{File.read(entry)}")
  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [program], output: File.join(dir, "text-#{value}"), return_status: true,
                                      value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "#{args.inspect} layout=#{value} GC=#{threshold.inspect}: #{out.inspect} #{err}\n--- CRuby\n#{expected[index].inspect}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
    # The boundary: a Turkish title whose case mapping needs a non-ASCII letter other than U+0130/U+0131 is refused at run
    # time, not mapped differently from CRuby.
    out, err, status = Open3.capture3(exe, 'title', '101', 'tr_TR', "\u00c7OK G\u00dcZEL")
    want = "#{exe}: String#upcase with an option of the character U+00C7 is not lowered yet (NotImplementedError)\n"
    raise "boundary layout=#{value}: #{status.exitstatus} #{out.inspect} #{err.inspect}" unless
      status.exitstatus == 1 && out.empty? && err == want
    checks += 1
  end
end
puts "Discourse TextCleaner: #{cases.size} cases, #{checks} checks passed (the whole file, 3 layouts, default/stress GC, " \
     'and the non-ASCII case-mapping boundary)'
