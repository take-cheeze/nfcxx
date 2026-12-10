#!/usr/bin/env bash
# The world dump (docs/notes/mrbbc-world-dump.md): scripts/mrbbc-world-dump.rb on app.rb, here.
#   - at the entry (--entry Game#main_loop): the program runs its boot and stops when the entry starts (it prints "before",
#     not "after"); the app layer has the program's classes, their mixins, methods (a define_method, an alias, an attr, a
#     singleton method), constants (with their values), a Struct, a builtin class it reopened (String#shout), and the methods
#     the boot ran (a reflective send's included) but not the entry;
#   - the stack: the core, then the build's gems each after the gems it depends on, each with its digest and those of its
#     base; --without-gem=time leaves mruby-time out (removed_gems); world.json tags each method with its layer;
#   - the layers are cached: a second program reuses them (the cached files are not written again);
#   - without --entry the dump is taken at exit (the program runs to its end); an entry the program never calls is dumped at
#     exit with entry_reached false;
#   - mrbbc_lower --dump-layer of an unknown layer is a usage error;
#   - the reflective sites (trace.rb): a send of a name known at run time in a method body is a site (its body, the path to
#     its irep, its pc and name) with the names it was called with; a send of the boot code is none. At the entry the trace
#     covers the boot ("trace": "entry"); with --until exit the world is still the one at the entry (the methods the boot ran
#     only), but the program runs to its end and the trace covers it ("exit"): a site in a block, a splatted public_send and a
#     method(name) included. world.json carries them. With the bc2cpp world built (build/bc2cpp/rpg-maker-clone), bc2cpp's
#     WorldDump finds each site in its own compile of trace.rb, and prunes what the traced names leave out only when trusted.
# Exit 77 (skip) without mrbc_rb (Prism; run under bundle exec) or the mruby tool.
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
export MRBC_FALLBACK=${MRBC_FALLBACK:-/nonexistent}
if [ ! -x "$MRBC" ] || [ ! -x "$root/build/mruby-tool/bin/mruby" ]; then
  echo "mrbbc-world-dump: skipped (needs mrbc_rb and the mruby tool)"
  exit 77
fi
export MRBC
work=$(mktemp -d "${TMPDIR:-/tmp}/mrbbc-world-dump.XXXXXX")
trap 'rm -rf "$work"' EXIT
src=$root/tools/mrbbc
# the lowerer (tests/mrbbc/lower/build_lower.sh: the lowering suite's build, kept for the same sources) and the nfcast-rb
# host (a copy of the build kept in build/nfcast-rb, scripts/nfcast-rb-build.rb --cached), at once
"$root/tests/mrbbc/lower/build_lower.sh" "$work/lower" &
lower_pid=$!
NFCAST_RB_UNHOSTED=1 ruby "$root/scripts/nfcast-rb-build.rb" --cached "$work/nfcast-rb" > /dev/null || exit 1
wait "$lower_pid" || exit 1
export MRBBC_LOWER=$work/lower NFCAST_RB=$work/nfcast-rb MRBBC_WORLD_CACHE=$work/cache
unset MRBBC_WORLD_DUMP MRBBC_WORLD_DUMP_AT NFCAST_RB_TIER NFCAST_RB_SO NFCAST_RB_SO_AFTER
dump="$root/scripts/mrbbc-world-dump.rb"
app=$root/tests/mrbbc/world_dump/app.rb
fail=0
bad() { echo "FAIL $*"; fail=1; }
trace=$root/tests/mrbbc/world_dump/trace.rb

out=$(ruby "$dump" "$app" -o "$work/at" --entry 'Game#main_loop' --without-gem=time 2>&1) || bad "the dump at the entry: $out"
[ "$out" = "$(printf 'hello x\nbefore')" ] || bad "the boot's output [$out] (the program stops when the entry starts)"
ruby -rjson -e '
  app = JSON.parse(File.read(File.join(ARGV[0], "app.json")))
  w = JSON.parse(File.read(File.join(ARGV[0], "world.json")))
  bad = ->(what) { puts "FAIL #{what}"; $fail = true }
  cls = ->(name) { app["classes"].find { |c| c["name"] == name } || {} }
  meth = ->(c, name, list = "methods") { (cls.(c)[list] || []).find { |m| m["name"] == name } || {} }
  e = app["entry"] || {}
  bad.("the entry #{e}") unless e["owner"] == "Game" && e["name"] == "main_loop" && !e["singleton"] && app["entry_reached"]
  entered = app["entered"].map { |m| "#{m["owner"]}#{m["singleton"] ? "." : "#"}#{m["name"]}" }
  %w[Game.boot Game#initialize Game#tick Greeter#greet].each { |m| bad.("the boot ran #{m}: #{entered}") unless entered.include?(m) }
  bad.("the entry is not a method the boot ran: #{entered}") if entered.include?("Game#main_loop")
  g = cls.("Game")
  bad.("Game: #{g.slice("kind", "super", "includes")}") unless g["kind"] == "class" && g["super"] == "Object" && g["includes"] == ["Greeter"]
  bad.("Game#key_up: #{meth.("Game", "key_up")}") unless meth.("Game", "key_up")["body"] == "define_method"
  s = meth.("Game", "step")
  bad.("Game#step: #{s}") unless s["body"] == "alias" && s["body_name"] == "tick" && s["body_owner"] == "Game"
  bad.("Game#initialize: #{meth.("Game", "initialize")}") unless meth.("Game", "initialize").values_at("visibility", "min", "max") == ["private", 1, 1]
  bad.("Game.boot") unless meth.("Game", "boot", "singleton_methods")["body"] == "method"
  bad.("Game#name") unless meth.("Game", "name")["name"] == "name"
  consts = cls.("Game")["constants"].to_h { |k| [k["name"], k["value"]] }
  bad.("Game constants: #{consts}") unless consts["SPEED"] == { "class" => "Integer", "value" => 3 } &&
                                             consts["TITLE"] == { "class" => "String", "length" => 4, "value" => "demo" }
  st = cls.("Settings")
  bad.("Settings: #{st.slice("super", "struct_members")}") unless st["super"] == "Struct" && st["struct_members"] == %w[width height]
  top = cls.("Object")["constants"].to_h { |k| [k["name"], k["value"]] }
  bad.("Object::Settings: #{top["Settings"]}") unless top["Settings"] == { "class" => "Class", "ref" => "Settings" }
  str = cls.("String")
  bad.("String#shout: #{str}") unless str["builtin"] && meth.("String", "shout")["body"] == "method"
  bad.("Integer is in the app layer though the program left it alone") unless cls.("Integer").empty?
  # the stack
  names = w["stack"].map { |l| l["layer"] }
  bad.("the stack starts #{names.first(2)}") unless names.first == "core" && names.last == "app"
  bad.("removed gems #{w["removed_gems"]}") unless w["removed_gems"] == ["mruby-time"] && !names.include?("mruby-time")
  digests = w["stack"].to_h { |l| [l["layer"], l["digest"]] }
  w["stack"].each_with_index do |l, i|
    bad.("#{l["layer"]} has no digest") unless l["digest"].to_s.size == 64
    (l["base"] || []).each do |b|
      j = names.index(b["layer"])
      bad.("#{l["layer"]} stands on #{b["layer"]}, which is not under it") unless j && j < i && digests[b["layer"]] == b["digest"]
    end
  end
  layer_file = JSON.parse(File.read(File.join(ARGV[0], "layers/mruby-enum-lazy.json")))
  bad.("mruby-enum-lazy base #{layer_file["base"]}") unless layer_file["base"].map { |b| b["layer"] } == %w[core mruby-enumerator mruby-enum-ext]
  wc = ->(name) { w["classes"].find { |c| c["name"] == name } }
  ws = wc.("String")
  bad.("world String: #{ws&.slice("layer", "reopened_in")}") unless ws["layer"] == "core" && ws["reopened_in"].include?("app") &&
                                                               ws["reopened_in"].include?("mruby-string-ext")
  layers = ws["methods"].group_by { |m| m["layer"] }.transform_values { |v| v.map { |m| m["name"] } }
  bad.("world String methods by layer: #{layers.keys}") unless layers["app"] == ["shout"] && layers["core"]&.include?("upcase")
  bad.("world Game: #{wc.("Game")&.slice("layer")}") unless wc.("Game")["layer"] == "app"
  order = wc.("Game")["methods"].map { |m| m["name"] }
  bad.("world Game methods in definition order: #{order}") unless order.index("initialize") < order.index("key_up")
  bad.("a send of the boot is no reflective site: #{app["reflective_sites"]}") unless app["reflective_sites"] == [] &&
                                                                                    app["trace"] == "entry"
  exit($fail ? 1 : 0)
' "$work/at" || fail=1

# the reflective sites: at the entry, the boot's calls of them
out=$(ruby "$dump" "$trace" -o "$work/trace-at" --entry 'Game#main_loop' 2>&1) || bad "the trace at the entry: $out"
[ "$out" = before ] || bad "the trace at the entry: the output [$out]"
ruby -rjson -e '
  app = JSON.parse(File.read(ARGV[0]))
  sites = app["reflective_sites"]
  ok = app["trace"] == "entry" && sites.size == 1 &&
       sites[0].slice("owner", "method", "singleton", "path", "sym", "calls", "complete", "names") ==
       { "owner" => "Game", "method" => "handle", "singleton" => false, "path" => "", "sym" => "send", "calls" => 1,
         "complete" => true, "names" => ["on_up"] } && sites[0]["pc"].is_a?(Integer)
  puts "FAIL the trace at the entry: #{app["trace"]} #{sites}" unless ok
  exit(ok ? 0 : 1)
' "$work/trace-at/app.json" || fail=1
# --until exit: the world at the entry, the trace to the end
out=$(ruby "$dump" "$trace" -o "$work/trace-exit" --entry 'Game#main_loop' --until exit 2>&1) || bad "the trace to exit: $out"
[ "$out" = "$(printf 'before\nu\nafter')" ] || bad "the trace to exit: the output [$out] (the program runs to its end)"
ruby -rjson -e '
  app = JSON.parse(File.read(File.join(ARGV[0], "app.json")))
  w = JSON.parse(File.read(File.join(ARGV[0], "world.json")))
  bad = ->(what) { puts "FAIL #{what}"; $fail = true }
  bad.("the trace to exit: #{app.slice("trace", "entry_reached")}") unless app["trace"] == "exit" && app["entry_reached"]
  entered = app["entered"].map { |m| m["name"] }
  bad.("the methods the boot ran are those before the entry: #{entered}") unless entered == %w[handle on_up]
  by = app["reflective_sites"].to_h { |s| [s["method"], s] }
  want = { "handle" => ["", "send", 2, %w[on_up on_down]], "each_key" => ["0", "__send__", 2, %w[on_up on_down]],
           "poke" => ["", "public_send", 1, %w[on_left]], "main_loop" => ["", "method", 1, %w[on_up]] }
  bad.("the sites: #{by.keys}") unless by.keys.sort == want.keys.sort
  want.each do |m, (path, sym, calls, names)|
    s = by[m] || {}
    bad.("the site of Game##{m}: #{s}") unless s["owner"] == "Game" && s["path"] == path && s["sym"] == sym &&
                                              s["calls"] == calls && s["names"] == names && s["complete"]
  end
  bad.("world.json: #{w.slice("trace")}") unless w["trace"] == "exit" && w["reflective_sites"] == app["reflective_sites"]
  exit($fail ? 1 : 0)
' "$work/trace-exit" || fail=1
world_root=$root/build/bc2cpp/rpg-maker-clone
if [ -x "$world_root/3rd/mruby/bin/mrbc" ]; then
  (cd "$world_root" && BC2CPP_WORLD_ROOT=$world_root MRBC=$world_root/3rd/mruby/bin/mrbc ruby -e '
    nf, src, dump = ARGV
    require "set"
    require File.join(nf, "bc2cpp/scripts/bc2cpp/check_support")
    require File.join(nf, "bc2cpp/tools/bc2cpp/registry")
    require File.join(nf, "bc2cpp/tools/bc2cpp/main_reachability")
    suite = FixtureCheck.new("world_dump_trace")
    suite.require_mrbc!
    w = WorldDump.read(dump)
    suite.compile(File.read(src)) do |ireps, root|
      registry = build_registry(ireps, root).first
      suite.check("bc2cpp finds every traced site in its bytecode", WorldDump.sites(w, ireps, registry).size == w.sites.size)
      keys = registry.values.flatten.select(&:irep).to_set { |d| "#{d.owner}##{d.name}" }
      run = ->(trust) { MainReachability.analyze(ireps, registry, WorldDump.roots(w), prunable_keys: keys, seed_named: false,
                                                 boot_world: w, trust_trace: trust) }
      trusted, untrusted = run.(true), run.(false)
      suite.check("trusted, the trace prunes what its names leave out (#{trusted.dead_keys.to_a.sort})",
                  trusted.refusals.empty? && trusted.dead_keys == Set["Game#on_right"])
      suite.check("without the opt-in every body is kept (would prune #{untrusted.would_prune.to_a.sort})",
                  !untrusted.refusals.empty? && untrusted.dead_keys.empty? && untrusted.would_prune == Set["Game#on_right"])
    end
    suite.finish!
  ' "$root" "$trace" "$work/trace-exit/world.json") > "$work/bc2cpp.out" 2>&1 || bad "bc2cpp on the trace: $(cat "$work/bc2cpp.out")"
else
  echo "mrbbc-world-dump: bc2cpp's side of the trace not checked (no bc2cpp world in build/bc2cpp/rpg-maker-clone)"
fi

# the cache: a second program reuses the layers
stamp=$(stat -c %Y "$work"/cache/layers/*/core.json 2> /dev/null || stat -f %m "$work"/cache/layers/*/core.json)
sleep 1
printf 'class Other; def run; 1; end; end\nOther.new.run\n' > "$work/other.rb"
ruby "$dump" "$work/other.rb" -o "$work/exit" > "$work/exit.out" 2>&1 || bad "the dump at exit: $(cat "$work/exit.out")"
again=$(stat -c %Y "$work"/cache/layers/*/core.json 2> /dev/null || stat -f %m "$work"/cache/layers/*/core.json)
[ "$stamp" = "$again" ] || bad "the cached core layer was written again"
[ "$(ls -d "$work"/cache/layers/* | wc -l)" -eq 1 ] || bad "a second layer cache entry for the same table"
ruby -rjson -e '
  w = JSON.parse(File.read(ARGV[0]))
  ok = w["at"] == "exit" && w["entry"].nil? && w["entry_reached"] && w["entered"].map { |m| m["name"] } == ["run"] &&
       w["removed_gems"] == []
  puts "FAIL the dump at exit: #{w.slice("at", "entry", "entry_reached", "entered", "removed_gems")}" unless ok
  exit(ok ? 0 : 1)
' "$work/exit/world.json" || fail=1

# an entry the program never calls: dumped at exit, entry_reached false, after the whole run
out=$(ruby "$dump" "$app" -o "$work/never" --entry 'Game#nothing' 2>&1)
case $out in *after*"never called"*) ;; *) bad "an entry never called: [$out]" ;; esac
ruby -rjson -e 'exit(JSON.parse(File.read(ARGV[0]))["entry_reached"] == false ? 0 : 1)' "$work/never/app.json" ||
  bad "an entry never called is not marked entry_reached false"

"$work/lower" --dump-layer=no-such-layer > /dev/null 2>&1
[ $? = 2 ] || bad "--dump-layer of an unknown layer is not a usage error"

if [ $fail = 0 ]; then echo "mrbbc-world-dump: ok"; fi
exit $fail
