# an optional require that CRuby cannot load raises LoadError in the closed program too (MRBBC_MISSING_FEATURES)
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
puts [loaded, versioned, present].inspect
