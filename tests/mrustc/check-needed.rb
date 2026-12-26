#!/usr/bin/env ruby
# frozen_string_literal: true
# What the translator lowers with an assembly cache (MonomirNeeded, scripts/monomir-function-cache.rb): what something refers to and
# has no entry, no more and no less. And an entry may call the helpers that come with it (PathbAsmEntry::HELPERS).
require "tmpdir"
require "open3"

Dir.chdir(File.expand_path("../..", __dir__))
require "./scripts/monomir-function-cache"

# A cache with the entries of KEPT, a name => the names that it refers to.
Kept = Struct.new(:kept, :asked) do
  def left?(name) = (asked << name; kept.key?(name))
  def refs(name) = kept.fetch(name, [])
end
needed = lambda do |kept, functions, roots|
  cache = Kept.new(kept, [])
  made = MonomirNeeded.new(cache, functions)
  made.names(roots)
  [made, cache]
end
functions = [["ZRa", "CALL ZRb(ZRType)"], ["ZRb", "DROP ZRc"], ["ZRc", ""], ["ZRd", "CALL ZRd()"], ["ZRe__DOLLAR__1", "CALL ZRb()"], ["ZRf", ""]]
made, cache = needed.call({}, functions, ["ZRa"])
abort "what is named" unless made.take.keys.sort == %w[ZRa ZRb ZRc]
abort "asked for #{cache.asked}" unless cache.asked.sort == %w[ZRa ZRb ZRc]   # (an entry is read when something names it)
made, = needed.call({ "ZRa" => ["ZRf"] }, functions, ["ZRa"])
abort "a restored function refers to what its entry does" unless made.take.keys == ["ZRf"]
made, = needed.call({ "ZRb" => [] }, functions, ["ZRe$1", "ZRnone"])
abort "a hashed name" unless made.take.keys == ["ZRe$1"]
# what only the lowered text names
made, = needed.call({}, functions, ["ZRd"])
abort "a function that calls itself" unless made.take.keys == ["ZRd"]
made.lowered('(eval (call void &"ZRe__DOLLAR__1" %1)) (let %2 (ptr (struct "ZRf")) @"ZRc")')
abort "the names of the lowered text" unless made.take.keys.sort == ["ZRb", "ZRc", "ZRe$1"]
abort "nothing is new" unless made.take.empty?
made.lowered("(asm \"call ZRf\")")
abort "a string is no reference" unless made.take.empty?
made.lowered("(asm \"call ZRf\")", true)
abort "but in assembly" unless made.take.keys == ["ZRf"]
puts "ok   what is lowered"

body = "deps\nweak\nrefs ZRa abort\n1\nl 2\n\n\ntext"
abort "refs" unless PathbAsmEntry.refs(body) == %w[ZRa abort] && PathbAsmEntry.parse(body).refs == %w[ZRa abort]
abort "no refs" unless PathbAsmEntry.refs("deps\nweak\nrefs \n0\nx").empty?
abort "helpers" unless PathbAsmEntry.helpers("call __pathb_fence") == "#{PathbAsmEntry::FENCE}\n" &&
                       PathbAsmEntry.helpers("call __pathb_fence", { "__pathb_fence" => true }).empty? && PathbAsmEntry.helpers("ret").empty?

# A program with threads: the edit lowers main and what is its own, and prints what a build without a cache does. One edit names a
# function of the library that the build before left out, and one stops using what is in the entries.
SOURCE = <<'RS'
use std::sync::{Arc, Mutex, atomic::{AtomicUsize, Ordering}};
fn main() {
    let n = Arc::new(AtomicUsize::new(NUMBER));
    let v = Arc::new(Mutex::new(vec![1u64]));
    let h: Vec<_> = (0..3u64).map(|i| { let (n, v) = (n.clone(), v.clone());
        std::thread::spawn(move || { n.fetch_add(1, Ordering::SeqCst); v.lock().unwrap().push(i); i }) }).collect();
    let s: u64 = h.into_iter().map(|h| h.join().unwrap()).sum();
    println!("{} {} {}", n.load(Ordering::SeqCst), v.lock().unwrap().len(), s);
    MORE
}
RS
dir = Dir.mktmpdir
begin
  rs = "#{dir}/p.rs"
  build = lambda do |source, *cached|
    File.write(rs, source)
    text, status = Open3.capture2e("scripts/mrustc-monomir.sh", *cached, rs, "-o", "#{dir}/p", "-O")
    abort "a build failed: #{text}" unless status.success? && text.empty?
    out, status = Open3.capture2e("#{dir}/p")
    abort "the program failed: #{out}" unless status.success?
    out
  end
  sources = [["5", ""], ["6", ""], ["6", "drop(n.clone()); let w = Arc::downgrade(&v); println!(\"{}\", w.upgrade().is_some());"],
             ["6", "let b: Result<u8, std::io::Error> = Err(std::io::Error::other(\"x\")); println!(\"{:?}\", b);"]].map do |number, more|
    SOURCE.sub("NUMBER", number).sub("MORE", more)
  end
  want = sources.map { |source| build.call(source) }
  counts = sources.zip(want).map do |source, expected|
    File.write("#{dir}/log", "")
    got = build.call(source, "--cache=#{dir}/cache", "--cache-log=#{dir}/log")
    abort "prints #{got}, not #{expected}" unless got == expected
    200.times { File.directory?("#{dir}/cache/mrustc/ssa") && !File.exist?("#{dir}/cache/mrustc/filling") ? break : sleep(0.05) }
    File.read("#{dir}/log")[/^mrustc-asm hits=\d+ misses=(\d+)/, 1].to_i
  end
  # (112 of a program like this one were lowered by every build)
  abort "the edit lowered #{counts[1]} functions" unless counts[1].between?(1, 30)
  puts "ok   lowered by the first build #{counts[0]}, by the edits #{counts.drop(1).join(' ')}"
ensure
  # (the last build's own work for the next one can still be writing there: gone when that ends)
  tries = 0
  begin
    FileUtils.remove_entry(dir)
  rescue Errno::ENOTEMPTY, Errno::ENOENT
    raise if (tries += 1) > 100

    sleep 0.1
    retry if File.exist?(dir)
  end
end
