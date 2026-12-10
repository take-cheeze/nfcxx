# frozen_string_literal: true
require 'rbconfig'
require 'shellwords'

# The CRuby command a script world compares its native build against, run once per case (thousands of times a world).
#
# Under `bundle exec` every child Ruby inherits RUBYOPT=-rbundler/setup and re-resolves the Gemfile at startup: ~130 ms a
# run, against ~15 ms for the script's own work in a typical case. When this process runs under Bundler, the reference
# instead starts with --disable-gems and the bundle's load path (this process's, which Bundler already resolved) as -I
# flags: the same gem versions (prism, rbs, ...) are found in the same order, without RubyGems or Bundler starting.
# error_highlight, did_you_mean and syntax_suggest do not depend on RubyGems (gem_prelude.rb loads them by their own
# --enable flags), so an uncaught exception's report is unchanged. Outside Bundler the command is plain `ruby SCRIPT`.
# Run as a script it prints the command as shell words (with `env` for RUBYOPT) for a shell suite to start Ruby tools with:
#   read -ra fast_ruby < <(ruby bc2cpp/tools/script_world/reference_ruby.rb); "${fast_ruby[@]}" tool.rb ARGS
module ScriptWorldReferenceRuby
  BUNDLER_OPT = /(?:\A|\s)-r\s*\S*bundler\/setup(?=\s|\z)/

  def self.bundled?
    defined?(Bundler) && ENV['RUBYOPT'].to_s.match?(BUNDLER_OPT)
  end

  # the load path entries Bundler added (gem and extension directories under a gem home), in order; directories a
  # parent script put on its own load path are not the reference's
  def self.gem_paths
    homes = [*Gem.path, Bundler.bundle_path.to_s].map { |dir| File.expand_path(dir) }.uniq
    $LOAD_PATH.map(&:to_s).select { |path| homes.any? { |home| path.start_with?("#{home}/") } }
  end

  # [env, argv prefix]: run as Open3.capture3(env, *prefix, SCRIPT, *ARGS); merge env into any other env the case sets
  def self.command
    @command ||=
      if bundled? && ENV['BC2CPP_REFERENCE_RUBY_BUNDLER'] != '1'
        rubyopt = ENV['RUBYOPT'].to_s.gsub(BUNDLER_OPT, ' ').strip
        [{ 'RUBYOPT' => rubyopt.empty? ? nil : rubyopt }, [RbConfig.ruby, '--disable-gems', *gem_paths.map { |p| "-I#{p}" }]]
      else
        [{}, [RbConfig.ruby]]
      end
  end
end

if $PROGRAM_NAME == __FILE__
  env, argv = ScriptWorldReferenceRuby.command
  words = env.key?('RUBYOPT') ? ['env', env['RUBYOPT'] ? "RUBYOPT=#{env['RUBYOPT']}" : '-uRUBYOPT', *argv] : argv
  puts Shellwords.join(words)
end
