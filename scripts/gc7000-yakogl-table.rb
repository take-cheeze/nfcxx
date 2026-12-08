#!/usr/bin/env ruby
# Reads one of yakogl's generated Vivante tables (tests/reference/vivante_blobs.rs: what Mesa's etnaviv compiler
# made of yakogl's shaders) and writes it as plain text for build/gc7000 check (docs/notes/gc7000.md):
#
#   scripts/gc7000-yakogl-table.rb TABLE.rs OUTDIR
#
# OUTDIR/index.txt holds one block a shader, OUTDIR/src/<sha256>.glsl its GLSL text (the table's SHC_SOURCE_TABLE,
# matched to each row by the SHA-256 the row carries). A block:
#
#   blob NAME STAGE(vert|frag) KEY TEMPS SHA256
#   code DWORD...                                   (hex)
#   in REG SLOT COMPONENTS INTERP NAME              (one a line; also "out")
#   regs POS PSIZE ID COLOR DEPTH                   (255: none)
#   const KIND DATA                                 (one a dword of the constant file; DATA hex)
#   uniform NAME DWORD_OFF DWORDS GL_TYPE ARRAY_LEN BINDING
#   end
require 'digest'

abort 'usage: gc7000-yakogl-table.rb TABLE.rs OUTDIR' unless ARGV.size == 2
text = File.read(ARGV[0])
out = ARGV[1]
Dir.mkdir(out) unless Dir.exist?(out)
Dir.mkdir("#{out}/src") unless Dir.exist?("#{out}/src")

def unescape(s)
  s.gsub(/\\(.)/) { { 'n' => "\n", 't' => "\t", '0' => "\0", 'r' => "\r" }.fetch(Regexp.last_match(1), Regexp.last_match(1)) }
end

arrays = {}
text.scan(/static (\w+): \[[^;\]]+; \d+\] = \[(.*?)\n\];/m) { |name, body| arrays[name] = body }

sources = {}
src_start = text.index('pub static SHC_SOURCE_TABLE') or abort 'no SHC_SOURCE_TABLE'
text[src_start..].scan(/ShcSource \{\s*name: "((?:[^"\\]|\\.)*)",\s*text: concat!\((.*?)\),\s*\},/m) do |_name, parts|
  s = parts.scan(/"((?:[^"\\]|\\.)*)"/).map { |(p)| unescape(p) }.join.chomp("\0")
  sources[Digest::SHA256.hexdigest(s)] = s
end

tab_start = text.index('pub static SHC_BLOB_TABLE') or abort 'no SHC_BLOB_TABLE'
tab = text[tab_start...src_start]
rows = tab.split(/\n    ShcBlob \{/)[1..]
idx = +''
missing = 0
rows.each do |r|
  sha = r[/sha256: \[(.*?)\]/m, 1].scan(/0x(\h\h)/).join
  name = unescape(r[/name: "((?:[^"\\]|\\.)*)"/, 1]).chomp("\0")
  stage = r[/stage: (\w+)/, 1] == 'SHC_STAGE_VERTEX' ? 'vert' : 'frag'
  key = r[/\n        blend_key: (\d+)/, 1]
  temps = r[/temps: (\d+)/, 1]
  code = arrays.fetch(r[/usc: (\w+)\.as_ptr/, 1]).scan(/0x(\h+)/).flatten
  idx << "blob #{name.tr(' ', '_')} #{stage} #{key} #{temps} #{sha}\n"
  idx << "code #{code.join(' ')}\n"
  %w[in_ out].each do |io|
    body = r[/#{io}: pad_io\(\[(.*?)\]\)/m, 1] or next
    body.scan(/ShcVivIo \{ reg: (\d+), slot: (\d+), components: (\d+), interp: (\d+), name: cname\("([^"]*)"\) \}/) do |reg, slot, c, i, n|
      idx << "#{io.chomp('_')} #{reg} #{slot} #{c} #{i} #{n}\n"
    end
  end
  regs = %w[vs_pos_out_reg vs_pointsize_out_reg vs_id_in_reg ps_color_out_reg ps_depth_out_reg].map { |f| r[/#{f}: (\d+)/, 1] }
  idx << "regs #{regs.join(' ')}\n"
  if (cc = r[/const_contents: (\w+)\.as_ptr/, 1])
    kinds = arrays.fetch(cc).scan(/\d+/)
    data = arrays.fetch(r[/const_data: (\w+)\.as_ptr/, 1]).scan(/0x(\h+)/).flatten
    kinds.zip(data).each { |k, d| idx << "const #{k} #{d}\n" }
  end
  if (un = r[/uniforms: (\w+)\.as_ptr/, 1])
    arrays.fetch(un).scan(/ShcUniform \{ name: cname\("([^"]*)"\), dword_off: (\d+), dwords: (\d+), gl_type: (0x\h+), array_len: (\d+), binding: (\d+)/) do |u|
      idx << "uniform #{u.join(' ')}\n"
    end
  end
  idx << "end\n"
  if sources[sha]
    File.write("#{out}/src/#{sha}.glsl", sources[sha])
  else
    missing += 1
  end
end
File.write("#{out}/index.txt", idx)
puts "gc7000-yakogl-table: #{rows.size} shaders, #{sources.size} sources, #{missing} rows without a source -> #{out}"
