# Gem.loaded_specs of a program with the list of discourse-world-sources.rb --gem-specs (CRuby runs this without RubyGems)
if defined?(Gem::Specification)
  Gem::Specification.closed("tool", "1.10.2", "/srv/gems/tool-1.10.2", ["lib", "ext"])
  spec = Gem.loaded_specs["tool"]
  puts spec.name, spec.full_name, spec.full_gem_path, spec.gem_dir, spec.require_paths, spec.full_require_paths
  p Gem.loaded_specs["none"]
else
  puts "tool", "tool-1.10.2", "/srv/gems/tool-1.10.2", "/srv/gems/tool-1.10.2", "lib", "ext"
  puts "/srv/gems/tool-1.10.2/lib", "/srv/gems/tool-1.10.2/ext"
  p nil
end
