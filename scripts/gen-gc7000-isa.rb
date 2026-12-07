#!/usr/bin/env ruby
# Generates tools/gc7000/isa_tables.inc, the Vivante GC7000 instruction table of tools/gc7000 (docs/notes/gc7000.md),
# from yakogl's gc7000-isa.json: Mesa 26.2.1's src/etnaviv/isa/etnaviv.xml (MIT, (c) 2023 Igalia S.L.) with the
# bitset inheritance already resolved per instruction by yakogl's tools/gc7000-isa/extract.py.
#
#   scripts/gen-gc7000-isa.rb [--json PATH] [-o tools/gc7000/isa_tables.inc] [--check]
#
# PATH defaults to $YAKOGL_TREE/docs/online-shaderc/isa/gc7000-isa.json. --check regenerates in memory and exits 1
# when the committed file differs. Only a run by hand needs the yakogl tree; the build uses the committed file.
#
# What the C++ side hard-codes is checked here instead of trusted: the layouts of the sub-bitsets it decodes
# itself (#instruction-dst, #instruction-src, #src-swizzle) and the enums it prints by name. A different layout
# stops the generator with the difference.
require 'json'
require 'digest'

root = File.expand_path('..', __dir__)
json = nil
out = File.join(root, 'tools/gc7000/isa_tables.inc')
check = false
args = ARGV.dup
until args.empty?
  a = args.shift
  case a
  when '--json' then json = args.shift
  when '-o' then out = args.shift
  when '--check' then check = true
  else abort "gen-gc7000-isa: unknown argument #{a}"
  end
end
json ||= File.join(ENV['YAKOGL_TREE'] || abort('gen-gc7000-isa: give --json or set YAKOGL_TREE'),
                   'docs/online-shaderc/isa/gc7000-isa.json')
text = File.binread(json)
t = JSON.parse(text)

def fail!(msg) = abort("gen-gc7000-isa: #{msg}")

# --- the sub-bitset layouts tools/gc7000/isa.cpp decodes by hand ---
def layout(t, name) = t['bitsets'].fetch(name)['fields'].to_h { |k, v| [k, [v['low'], v['high'], v['type']]] }
want = {
  '#instruction-dst' => { 'AMODE' => [0, 2, '#reg_addressing_mode'], 'REG' => [3, 9, 'uint'], 'COMPS' => [10, 13, '#wrmask'] },
  '#instruction-src' => { 'SRC_SWIZ' => [0, 7, '#src-swizzle'], 'SRC_NEG' => [8, 8, 'bool'], 'SRC_ABS' => [9, 9, 'bool'] },
  '#src-swizzle' => { 'SWIZ_X' => [0, 1, '#swiz'], 'SWIZ_Y' => [2, 3, '#swiz'], 'SWIZ_Z' => [4, 5, '#swiz'], 'SWIZ_W' => [6, 7, '#swiz'] },
  '#left-shift' => { 'LEFT_SHIFT' => [0, 2, 'uint'] },
}
want.each { |bs, w| (g = layout(t, bs)) == w or fail!("#{bs} is #{g}, tools/gc7000/isa.cpp expects #{w}") }
enums = {
  '#cond' => [[0, ''], [1, 'gt'], [2, 'lt'], [3, 'ge'], [4, 'le'], [5, 'eq'], [6, 'ne'], [7, 'and'], [8, 'or'], [9, 'xor'],
              [10, 'not'], [11, 'nz'], [12, 'gez'], [13, 'gz'], [14, 'lez'], [15, 'lz'], [22, 'selmsb']],
  '#type' => [[0, ''], [1, 's32'], [2, 's8'], [3, 'u16'], [4, 'f16'], [5, 's16'], [6, 'u32'], [7, 'u8']],
  '#reg_group' => [[0, 't'], [1, 'i'], [2, 'u'], [3, 'u'], [4, 'th'], [7, '']],
  '#reg_addressing_mode' => [[0, ''], [1, '[a.x]'], [2, '[a.y]'], [3, '[a.z]'], [4, '[a.w]']],
  '#rounding' => [[0, ''], [1, 'rtz'], [2, 'rtne'], [3, 'unkown'], [4, 'unkown2']],
  '#thread' => [[0, ''], [1, 't0'], [2, 't1']],
}
enums.each do |e, w|
  g = t['enums'].fetch(e)['values'].map { |v| [v['value'], v['display'].sub(/\A\./, '')] }
  g == w or fail!("enum #{e} is #{g}, tools/gc7000/isa.cpp expects #{w}")
end

# --- the field kinds the C++ side knows ---
KIND = {
  'bool' => 'K_BOOL', 'bool_inv' => 'K_BOOL_INV', 'uint' => 'K_UINT', 'int' => 'K_UINT', 'absbranch' => 'K_TARGET',
  '#cond' => 'K_COND', '#rounding' => 'K_ROUND', '#reg_addressing_mode' => 'K_AMODE', '#reg_group' => 'K_RGROUP',
  '#wrmask' => 'K_WRMASK', '#instruction-dst' => 'K_DST', '#instruction-src' => 'K_SRC', '#src-swizzle' => 'K_SWIZ',
  '#left-shift' => 'K_LSHIFT',
}
FIELDS = %w[SAT TYPE_BIT2 TYPE_BIT01 DST_USE DST COMPS UNK RMODE PMODE SKPHP LOW_HALF HIGH_HALF DST_FULL COND
            SRC0_USE SRC0_REG SRC0 SRC0_AMODE SRC0_RGROUP SRC1_USE SRC1_REG SRC1 SRC1_AMODE SRC1_RGROUP
            SRC2_USE SRC2_REG SRC2 SRC2_AMODE SRC2_RGROUP TEX_ID TEX_SWIZ LEFT_SHIFT LOCAL DENORM TARGET]

def bits(low, high, value, mask)
  w = high - low + 1
  [((value & mask) & ((1 << w) - 1)) << low, (mask & ((1 << w) - 1)) << low]
end

rows = []
t['instructions'].each do |name, i|
  i['size'] == 128 or fail!("#{name}: size #{i['size']}")
  val = msk = 0
  i['patterns'].each do |p|
    v, m = bits(p['low'], p['high'], p['value'], p['mask'])
    val = (val & ~m) | v
    msk |= m
  end
  fields = i['fields'].map do |fname, f|
    FIELDS.include?(fname) or fail!("#{name}: field #{fname} is not one tools/gc7000/isa.hpp knows")
    kind = KIND[f['type']] or fail!("#{name}.#{fname}: type #{f['type']} has no kind")
    fm = ((1 << (f['high'] - f['low'] + 1)) - 1) << f['low']
    (fm & msk).zero? or fail!("#{name}.#{fname} overlaps the pinned bits")
    [fname, f['low'], f['high'], kind]
  end
  # SRCn_USE is a field in some forms (texld's optional SRC2) and a pinned bit in the rest
  fields.sort_by! { |f| FIELDS.index(f[0]) }
  rows << [name, i['opcode'], val, msk, fields]
end
names = rows.map(&:first)
names.uniq.size == names.size or fail!('duplicate mnemonics')

hex128 = ->(x) { format('{0x%016xull, 0x%016xull}', x & ((1 << 64) - 1), x >> 64) }
s = +''
s << "// GENERATED by scripts/gen-gc7000-isa.rb from yakogl's docs/online-shaderc/isa/gc7000-isa.json. DO NOT EDIT.\n"
s << "// The encodings are Mesa #{t['provenance']['mesa_version']}'s src/etnaviv/isa/etnaviv.xml " \
     "(MIT, #{t['provenance']['source_copyright']}),\n"
s << "// as yakogl's tools/gc7000-isa/extract.py resolved them per instruction (yakogl: Apache-2.0, Signal Slot, Inc.).\n"
s << "// etnaviv.xml sha256 #{t['provenance']['input_sha256']['etnaviv.xml']}\n"
s << "// gc7000-isa.json sha256 #{Digest::SHA256.hexdigest(text)}\n\n"
s << "static_assert(F_COUNT == #{FIELDS.size}, \"tools/gc7000/isa.hpp's Field list is not the generator's\");\n"
FIELDS.each_with_index { |f, n| s << "static_assert(F_#{f} == #{n}, \"F_#{f}\");\n" }
s << "\n"
s << "static const OpDesc OPS[] = {\n"
rows.each do |name, opc, val, msk, fields|
  fs = fields.map { |f, lo, hi, k| "{F_#{f}, #{lo}, #{hi}, #{k}}" }.join(', ')
  s << "  {\"#{name}\", #{opc}, #{hex128[val]}, #{hex128[msk]}, #{fields.size}, {#{fs}}},\n"
end
s << "};\n"

if check
  File.exist?(out) && File.binread(out) == s and exit 0
  warn "gen-gc7000-isa: #{out} differs from what #{json} gives"
  exit 1
end
File.binwrite(out, s)
puts "gen-gc7000-isa: #{rows.size} instructions, #{FIELDS.size} field names -> #{out}"
