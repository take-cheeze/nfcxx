#!/usr/bin/env ruby
# Pinned Discourse lib/tiny_japanese_segmenter.rb (tests/mrbbc/discourse/upstream, checked against manifest.json), compiled
# whole and unchanged through mrbbc: the character-class Regexps of CHARTYPE (Regexp.compile of UTF-8 ranges), the score
# tables and TinyJapaneseSegmenter.segment. Each case runs in three value layouts with default and stress GC and must match
# CRuby byte for byte.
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

name = 'tiny_japanese_segmenter.rb'
file = File.join(upstream, name)
raise "#{name} snapshot changed" unless Digest::SHA256.file(file).hexdigest == manifest.fetch('files').fetch(name)
if ENV['DISCOURSE_CHECKOUT']
  actual = File.join(ENV.fetch('DISCOURSE_CHECKOUT'), 'lib', name)
  raise "upstream differs: #{name}" unless File.binread(actual) == File.binread(file)
end
entry = File.join(fixtures, 'segmenter_entry.rb')

# One argument list per run; each argument is segmented on its own line ('-nil' is nil).
cases = [
  ['私の名前は中野です', 'ディスコースはオープンソースの掲示板ソフトウェアです', '今日は2026年12月8日、天気が良い。'],
  ['Rubyで書かれたウェブアプリケーション', 'ｶﾀｶﾅとＡＢＣと０１２', 'ﾃﾞｨｽｺｰｽﾞ', 'ヴァイオリンとヶ月と々〆'],
  ['-nil', '', '   ', "\t\n", 'a', 'あ', '。'],
  ['一二三四五六七八九十百千万億兆円', '三千五百万人が東京都に住んでいる', '第１２３回全国大会'],
  ['すもももももももものうち', 'にわにはにわにわとりがいる', '東京特許許可局長今日急遽休暇許可拒否'],
  ['検索エンジンで日本語の単語を分割する', 'ユーザーがトピックに返信しました', 'カテゴリ「サポート」の新しい投稿'],
  ['mixed English と 日本語 text', 'emoji 😀 と絵文字🎉です', 'çafé と ナイーブ', 'Ⅻ章、①番目'],
  ['  前後に空白  ', 'タブ\tと改行\nを含む', '句読点、読点。感嘆符！疑問符？'],
  ['吾輩は猫である。名前はまだ無い。どこで生れたかとんと見当がつかぬ。何でも薄暗いじめじめした所でニャーニャー泣いていた事だけは記憶している。']
]

checks = 0
Dir.mktmpdir('mrbbc-discourse-segmenter') do |dir|
  reference = File.join(dir, 'reference.rb')
  File.write(reference, "require #{file.inspect}\n#{File.read(entry)}")
  expected = cases.map do |args|
    out, err, status = Open3.capture3({ 'LANG' => 'C.UTF-8' }, RbConfig.ruby, reference, *args)
    raise "reference failed for #{args.inspect}: #{err}" unless status.success? && err.empty?
    out.b
  end

  %w[8 4 16].each do |value|
    exe = ScriptWorldMrbbcBuild.build(sources: [file, entry], output: File.join(dir, "segmenter-#{value}"), value: value)
    [nil, '1'].each do |threshold|
      cases.each_with_index do |args, index|
        out, err, status = Open3.capture3({ 'MRBBC_GC_THRESHOLD' => threshold }, exe, *args)
        raise "segmenter #{args.inspect} layout=#{value} GC=#{threshold.inspect}:\n#{out}#{err}\nwant:\n#{expected[index]}" unless
          status.success? && err.empty? && out.b == expected[index]
        checks += 1
      end
    end
  end
end
texts = cases.sum(&:size)
puts "Discourse TinyJapaneseSegmenter: #{cases.size} runs of #{texts} texts, #{checks} differential checks passed " \
     '(whole file, 3 layouts, default/stress GC)'
