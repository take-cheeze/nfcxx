# frozen_string_literal: true
# The translator (scripts/monomir-to-pathb.rb) started before there is a dump to translate: a build that cannot use the
# session's backend worker (a first build, or one without a cache directory) starts this while mrustc runs, so Ruby's
# start and the scripts' loading take no time of their own (translator_start in scripts/mrustc-monomir.sh).
#
# One request on stdin, as the backend worker reads them: a count, then that many fields, each ended by a NUL. The
# fields are the file stderr goes to ("" for the inherited one), environment settings (NAME=VALUE), "--", files to load
# (what ruby -r would), "--", and the translator's arguments. The answer on stdout is its exit status. With no request
# (the build ended, or found its object in the cache) the process ends.

scripts = __dir__
$monomir_preload_only = true
load File.join(scripts, "monomir-to-pathb.rb")
%w[std scalarize loops inline drops alloc offset vector copies loads bytes asm parallel].each do |name|
  require File.join(scripts, "monomir-#{name}.rb")
end
# (the function cache's libraries; the cache itself only when the request names it, since its presence turns it on)
require "digest"
require "fileutils"
require "tempfile"

answer = $stdout.dup
$stdout.reopen($stderr)
count = $stdin.gets("\0")
exit(0) unless count

fields = Array.new(count.chomp("\0").to_i) { ($stdin.gets("\0") || exit(1)).chomp("\0") }
err = fields.shift
unless err.empty?
  $stderr.reopen(err, "a")
  $stdout.reopen($stderr)
end
settings = fields.shift(fields.index("--"))
fields.shift
files = fields.shift(fields.index("--"))
fields.shift
settings.each do |setting|
  name, value = setting.split("=", 2)
  ENV[name] = value
end
files.each { |file| require file }

# The process ends with the build: for a dump of ordinary size nothing it allocates needs collecting
# (NFCXX_SESSION_GC=1 keeps the collector on, as in a session).
input = fields.find { |arg| !arg.start_with?("--") }
GC.disable if ENV["NFCXX_SESSION_GC"].to_s.empty? && (File.size?(input) || 0) < 1_000_000

status = begin
  main(fields)
rescue SystemExit => e
  e.status
rescue StandardError => e
  $stderr.puts e.full_message(highlight: false)
  1
end
$stderr.flush
# (the driver goes on at the answer, not at the end of this process)
answer.puts(status)
answer.flush
