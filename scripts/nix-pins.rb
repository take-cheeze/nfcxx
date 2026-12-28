#!/usr/bin/env ruby
# frozen_string_literal: true
#
# nix/pins.json: the sources that the Nix package (nix/package.nix) fetches, each with its revision and the hash of its files. They are the
# submodules' own revisions and setup-pathb.sh's SoftFloat; EDG without its tests (docs/notes/nix-package.md).
#   ruby scripts/nix-pins.rb           rewrite it, after a submodule moved (its checkout has to be there)
#   ruby scripts/nix-pins.rb --remind  say so when 3rd/edg is checked out at another revision than nix/pins.json has (setup-edg.sh, setup-pathb.sh)
#   ruby scripts/nix-pins.rb --check   fail when a revision is another one, or a hash, for the sources that are checked out
require "digest"
require "json"
require "open3"

ROOT = File.expand_path("..", __dir__)
PINS = "#{ROOT}/nix/pins.json"
EDG_DIRS = %w[bases cmake dev_tools/bin include_c++ include_c99 lib_src src util].freeze

def git(dir, *args)
  out, status = Open3.capture2("git", "-C", dir, *args, binmode: true)
  abort "nix-pins: git -C #{dir} #{args.join(' ')} failed" unless status.success?
  out
end

# A Nix archive (what a store path's hash is of) of the tree REV in DIR's repository, given to the block in pieces
class Nar
  def initialize(dir, rev, dirs, &out)
    @out = out
    files = git(dir, "ls-tree", "-r", "-z", rev).split("\0").map { |l| l.match(/\A(\d+) (\w+) (\h+)\t(.*)\z/mn).captures }
    # git's sparse checkout (cone mode): the directories, and the files right in each directory above one
    files.select! { |f| dirs.any? { |d| "#{d}/".start_with?(f[3][%r{\A.*/}m].to_s) || f[3].start_with?("#{d}/") } } if dirs
    abort "nix-pins: #{dir} has submodules" if files.any? { |f| f[1] != "blob" }
    tree = {}
    files.each { |mode, _, id, path| path.split("/").then { |*up, name| up.inject(tree) { |t, d| t[d] ||= {} }[name] = [mode, id] } }
    IO.popen(["git", "-C", dir, "cat-file", "--batch"], "r+b") do |cat|
      @cat = cat
      str("nix-archive-1")
      node(tree)
    end
  end

  private

  def str(*strings) = strings.each { |s| @out.call([s.bytesize].pack("Q<") + s.b + "\0" * (-s.bytesize % 8)) }

  def blob(id)
    @cat.puts(id)
    size = @cat.gets.split[2].to_i
    @cat.read(size + 1).byteslice(0, size)
  end

  def node(entry)
    str("(", "type")
    if entry.is_a?(Hash)
      str("directory")
      entry.sort_by { |name, _| name.b }.each do |name, sub|
        str("entry", "(", "name", name, "node")
        node(sub)
        str(")")
      end
    elsif entry[0] == "120000"
      str("symlink", "target", blob(entry[1]))
    else
      str("regular")
      str("executable", "") if entry[0] == "100755"
      str("contents", blob(entry[1]))
    end
    str(")")
  end
end

def hash_of(dir, rev, dirs)
  sha = Digest::SHA256.new
  Nar.new(dir, rev, dirs) { |s| sha << s }
  "sha256-#{[sha.digest].pack('m0')}"
end

def submodule_rev(path) = git(ROOT, "ls-files", "-s", path)[/\A160000 (\h{40})/, 1] || abort("nix-pins: no submodule #{path}")
def submodule_url(path) = git(ROOT, "config", "-f", ".gitmodules", "submodule.#{path}.url").strip

if ARGV == ["--remind"]
  edg = "#{ROOT}/3rd/edg"
  head = File.exist?("#{edg}/.git") ? Open3.capture2("git", "-C", edg, "rev-parse", "HEAD", err: File::NULL)[0].strip : ""
  pinned = File.file?(PINS) ? JSON.parse(File.read(PINS)).dig("edg", "rev") : head
  warn "note: 3rd/edg is at #{head[0, 9]} and nix/pins.json at #{pinned[0, 9]}; for a commit: git add 3rd/edg && ruby scripts/nix-pins.rb" unless ["", pinned].include?(head)
  exit
end

softfloat = File.read("#{ROOT}/scripts/setup-pathb.sh").scan(/sf_commit=(\h{40})/).flatten.uniq
abort "nix-pins: setup-pathb.sh has #{softfloat.size} SoftFloat revisions" unless softfloat.size == 1
want = {
  "edg" => { "url" => submodule_url("3rd/edg"), "rev" => submodule_rev("3rd/edg"), "dirs" => EDG_DIRS },
  "softfloat" => { "url" => "https://github.com/ucb-bar/berkeley-softfloat-3", "rev" => softfloat[0] }
}
checkouts = { "edg" => "3rd/edg", "softfloat" => "build/softfloat-native" }
check = ARGV.delete("--check")
abort "usage: ruby scripts/nix-pins.rb [--check|--remind]" unless ARGV.empty?
pins = File.file?(PINS) ? JSON.parse(File.read(PINS)) : {}
bad = false
# the archives of "nfcxx nix" (nix/stages.nix): the URLs and SHA-256 pins of its setup scripts
def archives
  text = ->(f) { File.read("#{ROOT}/scripts/#{f}") }
  sqlite = text.("setup-sqlite.rb")
  zstd = text.("setup-zstd.rb")
  list = { "sqlite" => [sqlite[/^ZIP_URL = "(.*)"$/, 1], sqlite[/^ZIP_SHA256 = "(\h{64})"$/, 1]],
           "zstd" => [zstd[/^URL = "(.*)"$/, 1]&.gsub('#{VERSION}', zstd[/^VERSION = "(.*)"$/, 1].to_s), zstd[/^SHA256 = "(\h{64})"$/, 1]] }
  text.("setup-curl.rb").scan(/^  "([\w-]+)" => \["(https:[^"]+)", "(\h{64})"\],$/) { |name, url, sum| list[name] = [url, sum] }
  abort "nix-pins: the setup scripts do not have the five archives" unless list.size == 5 && list.values.flatten.all?
  list.to_h { |name, (url, sum)| [name, { "url" => url, "sha256" => sum }] }
end
archives.each do |name, pin|
  want[name] = pin
end
want.each do |name, pin|
  have = pins[name] || {}
  unless checkouts[name]
    next unless check

    if have == pin
      puts "ok   #{name}: URL and hash"
    else
      bad = true
      puts "FAIL #{name}: nix/pins.json has another URL or hash than its setup script: ruby scripts/nix-pins.rb"
    end
    next
  end
  dir = "#{ROOT}/#{checkouts[name]}"
  same = have.reject { |k, _| k == "hash" } == pin
  here = File.exist?("#{dir}/.git") && system("git", "-C", dir, "cat-file", "-e", "#{pin['rev']}^{commit}", err: File::NULL)
  pin["hash"] = if here then hash_of(dir, pin["rev"], pin["dirs"])
                elsif same || check then have["hash"]
                else abort "nix-pins: #{checkouts[name]} has not #{pin['rev']}: check it out first"
                end
  next unless check

  if same && have["hash"] == pin["hash"]
    puts "ok   #{name}: #{here ? 'revision and hash' : 'revision (not checked out: no hash)'}"
  else
    bad = true
    puts "FAIL #{name}: nix/pins.json has #{have['rev']} #{have['hash']}, the tree #{pin['rev']} #{pin['hash']}: ruby scripts/nix-pins.rb"
  end
end
exit(bad ? 1 : 0) if check
File.write(PINS, "#{JSON.pretty_generate(want)}\n")
