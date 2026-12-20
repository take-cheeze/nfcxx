# Gem::Version (the list has rubygems/version.rb) and an optional require that CRuby cannot load raises LoadError in the closed program too (MRBBC_MISSING_FEATURES)
loaded = begin
  require 'definitely_not_installed_feature_x'
  true
rescue LoadError => e
  e.path
end
versioned = begin
  require "fake_ext/#{RUBY_VERSION[0..2]}/native"
  true
rescue LoadError
  :versioned_missing
end
present = begin
  require 'set'
  :set
rescue LoadError
  :missing
end
gem_version = [Gem::Version.new('1.10.0') > Gem::Version.new('1.9.0'), Gem::Version.new('2.0.0.rc1').prerelease?, (Gem::Version.new('3.1') <=> Gem::Version.new('3.1.0')), Gem::Version.new('1.2.3').segments]
puts [loaded, versioned, present, gem_version].inspect
