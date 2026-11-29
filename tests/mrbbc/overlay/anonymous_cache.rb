# Compare the pinned upstream builder with the actual overlay, without Rails or Redis.
require "tmpdir"
require "fileutils"

root = File.expand_path("../../..", __dir__)
source = File.read(File.join(__dir__, "fixtures/anonymous_cache.rb"))
original = Module.new
original.module_eval(source)
upstream = original::Middleware::AnonymousCache

Dir.mktmpdir("discourse-cache") do |dir|
  FileUtils.mkdir_p("#{dir}/lib/middleware")
  File.write("#{dir}/lib/middleware/anonymous_cache.rb", source)
  patch = "#{root}/worlds/discourse/overlay/0002-anonymous-cache-key-static.patch"
  abort "overlay does not apply" unless system("patch", "-p1", "-F0", "-s", "-d", dir, in: patch)
  patched = Module.new
  patched.module_eval(File.read("#{dir}/lib/middleware/anonymous_cache.rb"))
  cache = patched::Middleware::AnonymousCache
  # Prove that first use never falls back to code generation.
  def cache.eval(*) = raise("runtime eval")
  helper = Object.new
  values = [true, false, nil, :true, "", "1,2", "gzip", "日本語", 0, "dark", 42, "a|b=c"]
  upstream.cache_key_segments.values.zip(values).each do |method, value|
    helper.define_singleton_method(method) { value }
  end
  expected = upstream.build_cache_key(helper)
  2.times { raise "cache key changed" unless cache.build_cache_key(helper) == expected }
  defaults = cache.cache_key_segments.dup
  changes = [
    ->(h) { h[:plugin] = "key_plugin" },
    ->(h) { h.delete(:m) },
    ->(h) { h[:m] = "key_other" },
    ->(h) { h[:m].replace("key_other") },
    ->(h) { value = h.delete(:m); h[:m] = value },
  ]
  changes.each do |change|
    cache.class_variable_set(:@@cache_key_segments, defaults.transform_values(&:dup))
    cache.remove_class_variable(:@@compiled) if cache.class_variable_defined?(:@@compiled)
    change.call(cache.cache_key_segments)
    begin
      cache.build_cache_key(helper)
    rescue RuntimeError => e
      raise unless e.message.include?("default segments only")
      raise "failed check marked compiled" if cache.class_variable_defined?(:@@compiled)
    else
      raise "changed segments accepted"
    end
  end
end
puts "ok: Discourse cache key parity, no eval, and changed segments rejected"
