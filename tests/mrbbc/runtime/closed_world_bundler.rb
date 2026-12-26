# frozen_string_literal: true

# Bundler for a closed world: the bundle was resolved when the program was built and its gems are compiled in, so nothing of Bundler is
# (scripts/mrbbc-gem-sources.rb leaves its files out). A program may still name its classes when it loads (Discourse's
# lib/plugin_gem.rb) and require its groups. A call of anything that would resolve or install a bundle is a NoMethodError.
module Bundler
  class BundlerError < StandardError; end
  class GemfileError < BundlerError; end
  class GemNotFound < BundlerError; end
  class SolveFailure < BundlerError; end
  class ProductionError < BundlerError; end
  class GemfileNotFound < BundlerError; end

  class Source
    class Rubygems < Source; end
    class Path < Source; end
    class Gemspec < Path; end
    class Git < Path; end
  end

  # (the gems' files ran where the recorded boot loaded them)
  def self.require(*_groups) = []
  def self.setup(*_groups) = self
  def self.with_unbundled_env = yield
end
