#!/usr/bin/env ruby
# Install the FPGA tools of docs/notes/veryl-fpga.md into build/veryl: the Veryl compiler (cargo, about 10 min) and, in a
# Python venv, Yosys, nextpnr-himbaechel for Gowin and Apycula's gowin_pack. All versions are pinned.
# Needs cargo and python3 with venv. openFPGALoader, which programs the board, is not installed here.
require_relative "setup-common"
include SetupCommon

VERYL = "0.23.0"
PACKAGES = ["yowasp-yosys==0.72.0.0.post1310", "yowasp-nextpnr-himbaechel-gowin==0.11.1.0.post826", "apycula==0.32"].freeze

out = "#{root_of(__FILE__)}/build/veryl"
must("cargo", "install", "veryl", "--version", VERYL, "--locked", "--root", out)
must("python3", "-m", "venv", "#{out}/venv") unless File.executable?("#{out}/venv/bin/pip")
must("#{out}/venv/bin/pip", "install", "-q", *PACKAGES)
puts "setup-veryl: installed into #{out}"
