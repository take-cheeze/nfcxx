#!/usr/bin/env ruby
# Usage: normalize.rb MODULE.s LABEL > LABEL.s
#
# Cut the function LABEL out of the assembly the nfcxx Lean route wrote (QBE's AT&T output) and rewrite it into the
# narrow dialect that Doppio's reader (`asm_text`) and Kraken's instruction model accept. The proofs of this directory
# are about the file this script writes, not about MODULE.s; the README lists each rewrite and whether it changes the
# bytes an assembler makes.
src, label = ARGV
abort "usage: normalize.rb MODULE.s LABEL" unless src && label
lines = File.readlines(src, chomp: true)
first = lines.index("#{label}:") or abort "normalize.rb: no label #{label} in #{src}"
last = (first...lines.size).find { |i| lines[i].start_with?(".size #{label},") } or abort "normalize.rb: no .size for #{label}"
out = [".text", ".globl #{label}", "#{label}:"]
names = {}
lines[(first + 1)...last].each do |l|
  s = l.strip
  next if s.empty?
  next if s.start_with?(".cfi_")           # unwind tables: no instruction bytes
  next if s.start_with?(".type ")          # written again below
  next if s == "endbr64"                   # not in Kraken's model: REMOVED (changes the bytes)
  next if s == "ud2"                       # not in Kraken's model: REMOVED (changes the bytes; it follows a call that does not return)
  next if s.start_with?("/*")
  # Local labels: the reader wants <function>__<name>. QBE numbers them through the whole module (.Lxbb342), so a
  # change anywhere in the module would move them: they are renamed b0, b1, ... in the order the function names them.
  s = s.gsub(/\.L(\w+)/) { "#{label}__b#{names[$1] ||= names.size}" }
  if s.end_with?(":")
    out << s
  elsif s == "ret"
    out << "\tretq"                        # same instruction, the spelling the reader wants
  elsif s == "leave"
    out << "\tmovq %rbp, %rsp" << "\tpopq %rbp" # not in Kraken's model: EXPANDED (changes the bytes, not the effect)
  else
    out << "\t#{s}"
  end
end
out << ".type #{label}, @function" << ".size #{label}, .-#{label}"
puts out
