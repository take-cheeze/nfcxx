# The parts of "nfcxx nix" that are written in Ruby (docs/notes/nix.md, "Ruby parts"). build/nfcnix starts this program when it
# first needs one, in its namespace, where /nix is the private store, through scripts/nfcxx-nix-helper, which takes the native
# build (NfcxxMrbbc::HELPER_LIST) when it is fresh. nfcnix keeps the Nix language, the builds and the store's database, and
# serves requests for them. The arguments are the numbers of the two pipes; the first line tells store (the host directory),
# tool (nfcnix itself) and scripts (this directory).
require "json"
require_relative "nfcxx-nix-host"
require_relative "nfcxx-nix-profile"
require_relative "nfcxx-nix-develop"
require_relative "nfcxx-nix-ref"
require_relative "nfcxx-nix-registry"
require_relative "nfcxx-nix-fetch"
require_relative "nfcxx-nix-lock"

begin
  abort "nfcxx-nix-helper: 'nfcxx nix' starts this program" unless ARGV.size == 2
  host = NixHost.new(IO.for_fd(ARGV[0].to_i, "r"), IO.for_fd(ARGV[1].to_i, "w"))
  fetcher = NixFetcher.new(host)
  host.serve do |call|
    case call["call"]
    when "parseRef" then NixRef.parse(call["ref"], call["base"], call["search"])
    when "showRef" then NixRef.show(call["input"])
    when "resolveRef" then fetcher.resolve(call["input"])
    when "fetch" then fetcher.fetch(call["input"], false, call["verify"] == true, true).to_h
    when "gitChanges" then fetcher.git_changes(call["input"])
    when "early" then fetcher.early(call["inputs"])
    when "clone" then fetcher.clone_flake(call["input"], call["dest"])
    when "overrideFlake" then fetcher.registries.override(call["from"], call["to"])
    when "registry" then fetcher.registries.command(call)
    when "lock" then NixLocker.new(host, fetcher, call["flags"]).lock(call["input"])
    when "profile" then NixProfile.new(host, call).run
    when "develop" then NixDevelop.new(host, call).shell
    when "print-dev-env" then NixDevelop.new(host, call).print
    else raise NixError, "unknown call '#{call["call"]}'"
    end
  end
rescue HostGone, Interrupt, Errno::EPIPE
  exit 1
end
