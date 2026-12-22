#!/usr/bin/env ruby
# Build a Veryl project into a bitstream for the Sipeed Tang Nano 20K (docs/notes/veryl-fpga.md), with the tools of
# scripts/setup-veryl.rb. DIR holds Veryl.toml and the pin file tn20k.cst; TOP is the top module as Veryl emits it
# (<project>_<module>). The bitstream is DIR/TOP.fs.
#   scripts/veryl-build.rb [--mhz=N] [DIR TOP]     (default: tests/veryl/blinky blinky_Blinky)
# nextpnr must meet N MHz (default 27, the board's oscillator); it does not make that clock.
require_relative "setup-common"
include SetupCommon

root = root_of(__FILE__)
mhz = 27
args = ARGV.reject { |arg| arg =~ /\A--mhz=(\d+)\z/ && (mhz = $1.to_i) }
abort "usage: scripts/veryl-build.rb [--mhz=N] [DIR TOP]" unless args.empty? || args.size == 2
dir, top = args.empty? ? ["#{root}/tests/veryl/blinky", "blinky_Blinky"] : args
tools = "#{root}/build/veryl"
abort "veryl-build: run scripts/setup-veryl.rb first" unless File.executable?("#{tools}/venv/bin/gowin_pack")
abort "veryl-build: no #{dir}/tn20k.cst" unless File.file?("#{dir}/tn20k.cst")

# The WebAssembly tools see the working directory, so they run inside DIR on relative paths.
Dir.chdir(dir) do
  must("#{tools}/bin/veryl", "build", "--quiet")
  lists = Dir.glob("*.f")
  abort "veryl-build: expected one file list in #{dir}, found #{lists.size}" unless lists.size == 1
  here = "#{Dir.pwd}/"
  sources = File.readlines(lists.first, chomp: true).reject(&:empty?).map { |path| path.delete_prefix(here) }
  File.write("#{top}.lut4.v", File.read("#{root}/scripts/veryl-lut4.v"))
  must("#{tools}/venv/bin/yowasp-yosys", "-q", "-p",
       "read_verilog -sv #{sources.join(' ')}; synth_gowin -top #{top}; techmap -map #{top}.lut4.v; opt_clean; write_json #{top}.json")
  File.delete("#{top}.lut4.v")
  if File.read("#{top}.json").match?(/"type": "MULT/)
    warn "veryl-build: nextpnr has no timing for multipliers, so meeting #{mhz} MHz says nothing about the paths through them"
  end
  must("#{tools}/venv/bin/yowasp-nextpnr-himbaechel-gowin", "-q", "--json", "#{top}.json", "--write", "#{top}.pnr.json",
       "--device", "GW2AR-LV18QN88C8/I7", "--vopt", "family=GW2A-18C", "--vopt", "cst=tn20k.cst", "--freq", mhz.to_s)
  must("#{tools}/venv/bin/gowin_pack", "-d", "GW2A-18C", "-o", "#{top}.fs", "#{top}.pnr.json")
  puts "veryl-build: #{File.expand_path("#{top}.fs")}"
end
