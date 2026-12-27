#!/usr/bin/env ruby
# The flip-flops behind a multiplier as the output register of its DSP block, in a netlist of Yosys's synth_gowin:
#   scripts/veryl-dsp-registers.rb NETLIST.json     changes the file
#
# On these chips the way to a flip-flop goes through the LUT beside it, so one with a product's bit costs that LUT too. A multiplier is changed if each bit of its output that is
# used goes to one flip-flop and nowhere else, and these have the same clock, enable and reset, of a kind that the register has: at the rising edge, to 0 at a reset, and 0 at the start.
require "json"

file = ARGV.fetch(0) { abort "usage: veryl-dsp-registers.rb NETLIST.json" }
netlist = JSON.parse(File.read(file))
# The flip-flops with their port for a reset and whether that waits for the clock.
KINDS = { "DFF" => nil, "DFFE" => nil, "DFFR" => ["RESET", "SYNC"], "DFFRE" => ["RESET", "SYNC"], "DFFC" => ["CLEAR", "ASYNC"], "DFFCE" => ["CLEAR", "ASYNC"] }.freeze
taken = multipliers = 0
netlist["modules"].each_value do |m|
  cells = m["cells"]
  next unless cells.each_value.any? { |c| %w[MULT9X9 MULT18X18].include?(c["type"]) }
  users = Hash.new { |h, k| h[k] = [] }
  m["ports"].each_value { |p| p["bits"].each { |b| users[b] << nil } }
  cells.each do |name, c|
    c["connections"].each { |port, bits| bits.each { |b| users[b] << [name, port] } unless c["port_directions"][port] == "output" }
  end
  ones = m["netnames"].each_value.flat_map { |n| n["bits"].zip(n.dig("attributes", "init").to_s.reverse.chars).filter_map { |b, v| b if v == "1" } }.to_h { |b| [b, true] }
  constant = ->(type, port) { cells.each_value.find { |c| c["type"] == type }&.dig("connections", port) }
  cells.values.each do |c|
    next unless %w[MULT9X9 MULT18X18].include?(c["type"])
    next if c["parameters"].any? { |k, v| k.end_with?("REG") && v.to_s.include?("1") } # its clock is in use
    out = c["connections"]["DOUT"]
    behind = out.map { |b| users.fetch(b, []) } # none for a bit that is not used
    next if behind.all?(&:empty?) || behind.any? { |u| u.size > 1 || (u.size == 1 && (u[0].nil? || u[0][1] != "D" || !KINDS.key?(cells[u[0][0]]["type"]))) }
    names = behind.map { |u| u.dig(0, 0) }
    flops = names.compact.map { |n| cells[n] }
    next if flops.any? { |f| ones[f["connections"]["Q"][0]] || f["parameters"]["INIT"].to_s.include?("1") }
    next unless flops.map { |f| [f["type"], f["connections"].values_at("CLK", "CE", "RESET", "CLEAR")] }.uniq.size == 1
    of = flops[0]["connections"]
    reset, mode = KINDS[flops[0]["type"]]
    controls = { "CLK" => of["CLK"], "CE" => of["CE"] || constant.call("VCC", "V"), "RESET" => reset ? of[reset] : constant.call("GND", "G") }
    next if controls.value?(nil)
    c["connections"].merge!(controls)
    c["parameters"].merge!("OUT_REG" => "1", "MULT_RESET_MODE" => mode || "SYNC")
    c["connections"]["DOUT"] = out.each_with_index.map { |b, i| names[i] ? cells[names[i]]["connections"]["Q"][0] : b }
    names.compact.each { |n| cells.delete(n) }
    taken += flops.size
    multipliers += 1
  end
end
File.write(file, JSON.generate(netlist))
puts "veryl-dsp-registers: #{taken} flip-flops in #{multipliers} multipliers"
