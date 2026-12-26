# frozen_string_literal: true
# Leaves what a build of a dump knows of it (the state of scripts/monomir-memo.rb) in a file for the source's next build:
#   ruby monomir-memo-learn.rb MEMO_FILE DUMP
# It is a process of its own because the state must be the dump's alone: a build's worker translates in its own process,
# whose globals, and whose values taken from the last state, are the translation's afterwards. It runs when the build has
# ended (scripts/mrustc-backend-session.rb, and warm_start in scripts/mrustc-monomir.sh).
$monomir_preload_only = true
load File.join(__dir__, "monomir-to-pathb.rb")
require_relative "monomir-std"
require_relative "monomir-memo"

memo_file, dump, used = ARGV
src = File.read(dump)
MonomirMemo.enable
MonomirMemo.load_file(memo_file)
monomir_learn(src, used && MonomirMemo.take_used(used))
MonomirMemo.save_file(memo_file)
