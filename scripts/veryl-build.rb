#!/usr/bin/env ruby
# Build a Veryl project into a bitstream for the Sipeed Tang Nano 20K (docs/notes/veryl-fpga.md), with the tools of
# scripts/setup-veryl.rb. DIR holds Veryl.toml and the pin file tn20k.cst; TOP is the top module as Veryl emits it
# (<project>_<module>). The bitstream is DIR/TOP.fs.
#   scripts/veryl-build.rb [DIR TOP]     (default: tests/veryl/blinky blinky_Blinky)
require_relative "setup-common"
include SetupCommon

root = root_of(__FILE__)
abort "usage: scripts/veryl-build.rb [DIR TOP]" unless ARGV.empty? || ARGV.size == 2
dir, top = ARGV.empty? ? ["#{root}/tests/veryl/blinky", "blinky_Blinky"] : ARGV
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
  must("#{tools}/venv/bin/yowasp-yosys", "-q", "-p",
       "read_verilog -sv #{sources.join(' ')}; synth_gowin -top #{top} -json #{top}.json")
  must("#{tools}/venv/bin/yowasp-nextpnr-himbaechel-gowin", "-q", "--json", "#{top}.json", "--write", "#{top}.pnr.json",
       "--device", "GW2AR-LV18QN88C8/I7", "--vopt", "family=GW2A-18C", "--vopt", "cst=tn20k.cst", "--freq", "27")
  must("#{tools}/venv/bin/gowin_pack", "-d", "GW2A-18C", "-o", "#{top}.fs", "#{top}.pnr.json")
  puts "veryl-build: #{File.expand_path("#{top}.fs")}"
end
