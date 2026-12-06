#!/usr/bin/env ruby
# frozen_string_literal: true
# Packets executed by a Hexagon program, from a qemu-hexagon log (docs/notes/uop-hexagon-measure.md):
#
#   qemu-hexagon -d in_asm,exec,nochain -D q.log prog.elf < in.bin > out.bin
#   ruby scripts/hexagon-qemu-profile.rb q.log [top]
#
# Each `IN:` block of the log lists the packets of a translation block, and each `Trace` line is one execution of the block at its
# address. Prints the total packets executed (an in-order VLIW core's cycles without stalls) and the `top` blocks (default 5) by packets,
# with their disassembly.
log, top = ARGV[0], (ARGV[1] || 5).to_i
abort "usage: hexagon-qemu-profile.rb q.log [top]" unless log
blocks = {}
runs = Hash.new(0)
cur = nil
File.foreach(log) do |line|
  if line.start_with?("IN:")
    cur = { pc: nil, text: [], packets: 0 }
  elsif cur && line.start_with?("0x")
    cur[:pc] ||= line[2, 8].to_i(16)
    cur[:text] << line.rstrip
    cur[:packets] += 1 if line.include?("{")
  elsif line.start_with?("Trace ")
    blocks[cur[:pc]] = cur if cur&.dig(:pc)
    cur = nil
    runs[line.split("/")[1].to_i(16)] += 1
  elsif cur && line.strip.empty? && cur[:pc]
    blocks[cur[:pc]] = cur
    cur = nil
  end
end
blocks[cur[:pc]] = cur if cur&.dig(:pc)
total = runs.sum { |pc, n| n * blocks.fetch(pc) { abort "no block at 0x#{pc.to_s(16)}" }[:packets] }
puts "packets executed: #{total}"
runs.map { |pc, n| [pc, n, n * blocks[pc][:packets]] }.sort_by { -_1[2] }.first(top).each do |pc, n, p|
  b = blocks[pc]
  printf("\n0x%08x: %d runs x %d packets = %d (%.1f%%)\n", pc, n, b[:packets], p, 100.0 * p / total)
  puts b[:text].first(40)
end
