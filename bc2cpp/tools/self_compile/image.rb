# frozen_string_literal: true

# The self-AOT image's stamp and the route scripts/bc2cpp takes (docs/notes/bc2cpp-self-aot.md, "Default route").
#
# build.rb (CRuby 4) records BUILD/image.json once the image has linked: the generation fingerprint it was built from
# (the same value as generation/fingerprint and generation/host.json), the world, the backend, the executables, and every
# file the image was made from with its SHA-256, size and mtime. The route check runs under any CRuby (no Prism, no RBS,
# no YJIT): it compares the stamp with the generation's fingerprint files and each recorded input, by stat first and by
# content only when the stat moved. It never recomputes the generation fingerprint itself (that needs CRuby 4, the
# toolchain versions and the bootstrap manifest).
#
#   ruby image.rb route   prints "bytecode", or "self", the image's mruby and its mrbc on three lines; exit 2 with a
#                         message on stderr for a bad BC2CPP_RUNNER or a forced self route that cannot run.

require 'digest'
require 'json'

module Bc2cppSelfImage
  STAMP = 'image.json'
  FORMAT = 1
  MODES = %w[auto bytecode self].freeze
  # Settings that configure the bytecode runner's build (scripts/setup-bc2cpp.sh): a caller who sets one asked for
  # that build, so auto keeps it.
  BYTECODE_SELECTORS = %w[BC2CPP_RUNNER_CXX BC2CPP_RUNNER_BUILD_DIR].freeze

  class Refused < StandardError; end

  module_function

  def build_dir(env = ENV, repo:)
    File.expand_path(env.fetch('BC2CPP_SELF_BUILD_DIR', File.join(repo, 'build', 'bc2cpp-self')))
  end

  def stat_key(path)
    st = File.stat(path)
    [st.size, "#{st.mtime.to_i}.#{format('%09d', st.mtime.nsec)}"]
  end

  # [[path, sha256, size, mtime], ...] for the image's input files, sorted and unique.
  def input_records(paths)
    paths.uniq.sort.map { |path| [path, Digest::SHA256.file(path).hexdigest, *stat_key(path)] }
  end

  # The originals of the sources baked into an image: the build's baked index (mruby-bc2cpp-sources) lists their
  # names, each relative to the tree or to the world (bake_sources.rb, baked_name).
  def baked_originals(index, tree:, world:)
    File.readlines(index, chomp: true).reject(&:empty?).map do |name|
      [tree, world].map { |root| File.join(root, "#{name}.rb") }.find { |path| File.file?(path) } ||
        raise("bc2cpp-self: baked source #{name} is in neither #{tree} nor #{world}")
    end
  end

  def write_stamp(out, fingerprint:, world:, backend:, cxx:, mruby:, mrbc:, ruby:, inputs:)
    File.write(File.join(out, STAMP), JSON.pretty_generate(
      'format' => FORMAT, 'fingerprint' => fingerprint, 'world' => File.realpath(world), 'backend' => backend,
      'cxx' => cxx, 'mruby' => mruby, 'mrbc' => mrbc, 'ruby' => ruby, 'inputs' => inputs))
  end

  # nil when the image in OUT is fresh for WORLD, else why not (the first difference found).
  def stale_reason(out, world:)
    stamp_path = File.join(out, STAMP)
    return "no #{stamp_path}" unless File.file?(stamp_path)

    stamp = JSON.parse(File.read(stamp_path))
    return "#{stamp_path} has format #{stamp['format'].inspect}, not #{FORMAT}" unless stamp['format'] == FORMAT

    generation = File.join(out, 'generation')
    fingerprint = File.join(generation, 'fingerprint')
    return "#{fingerprint} does not match the image" unless File.file?(fingerprint) &&
                                                           File.read(fingerprint) == stamp['fingerprint']
    host = File.join(generation, 'host.json')
    return "#{host} does not match the image" unless File.file?(host) &&
                                                    JSON.parse(File.read(host))['fingerprint'] == stamp['fingerprint']
    %w[mruby mrbc].each do |key|
      return "#{stamp[key]} is missing" unless File.file?(stamp[key].to_s) && File.executable?(stamp[key])
    end
    current = File.directory?(world) ? File.realpath(world) : world
    return "built for the world #{stamp['world']}, not #{current}" unless stamp['world'] == current

    stamp.fetch('inputs').each do |path, sha, size, mtime|
      return "#{path} is missing" unless File.file?(path)
      next if stat_key(path) == [size, mtime]
      return "#{path} changed" unless Digest::SHA256.file(path).hexdigest == sha
    end
    nil
  rescue JSON::ParserError, KeyError, TypeError, SystemCallError => e
    "#{stamp_path} is unreadable (#{e.message.lines.first.chomp})"
  end

  # The caller's settings the image cannot honor: [the setting, whether auto should stay quiet about it].
  def incompatible(env, out)
    require_relative '../../host-libs/mruby-bc2cpp-runner/mrblib/runner'
    dynamic = BC2CPPRunner::SELF_DYNAMIC_OPTIONS.select { |key| env[key] }
    dynamic << 'BC2CPP_STRICT_KEYS=0' if env['BC2CPP_STRICT_KEYS'] == '0'
    return "#{dynamic.join(', ')} (changes the fixed compiler definition graph)" unless dynamic.empty?

    selector = BYTECODE_SELECTORS.find { |key| env[key] && !env[key].empty? }
    return "#{selector} (configures the bytecode runner's build)" if selector

    backend = env['NFCXX_BACKEND']
    stamp_path = File.join(out, STAMP)
    if backend && !backend.empty? && File.file?(stamp_path)
      built = JSON.parse(File.read(stamp_path))['backend'] rescue nil
      return "NFCXX_BACKEND=#{backend} (the image was built with #{built})" if built && built != backend
    end
    nil
  end

  # [:bytecode, note-or-nil] or [:self, mruby, mrbc]; raises Refused for a bad mode or a forced self route that cannot run.
  def route(env = ENV, repo:, world:)
    mode = env['BC2CPP_RUNNER'].to_s
    mode = 'auto' if mode.empty?
    raise Refused, "BC2CPP_RUNNER must be one of #{MODES.join(', ')} (got #{mode})" unless MODES.include?(mode)
    return [:bytecode, nil] if mode == 'bytecode'

    out = build_dir(env, repo: repo)
    if (setting = incompatible(env, out))
      raise Refused, "BC2CPP_RUNNER=self: the self-AOT image cannot run with #{setting}" if mode == 'self'

      return [:bytecode, nil]
    end
    if (reason = stale_reason(out, world: world))
      if mode == 'self'
        raise Refused, "BC2CPP_RUNNER=self: the self-AOT image in #{out} is not usable: #{reason}; " \
                       'rebuild it with scripts/setup-bc2cpp-self.sh'
      end
      # Quiet when no image was ever built: a checkout without one behaves as before.
      note = File.file?(File.join(out, STAMP)) ? "bc2cpp: the self-AOT image in #{out} is stale (#{reason}); " \
             'using the bytecode runner (rebuild: scripts/setup-bc2cpp-self.sh; quiet: BC2CPP_RUNNER=bytecode)' : nil
      return [:bytecode, note]
    end
    stamp = JSON.parse(File.read(File.join(out, STAMP)))
    [:self, stamp.fetch('mruby'), stamp.fetch('mrbc')]
  end
end

if $PROGRAM_NAME == __FILE__
  abort 'usage: image.rb route' unless ARGV == ['route']
  repo = File.expand_path('../../..', __dir__)
  world = ENV['BC2CPP_WORLD_ROOT'] || ENV['BC2CPP_RPG_DIR'] || File.join(repo, 'build/bc2cpp/rpg-maker-clone')
  begin
    kind, *rest = Bc2cppSelfImage.route(ENV, repo: repo, world: File.expand_path(world))
  rescue Bc2cppSelfImage::Refused => e
    warn "bc2cpp: #{e.message}"
    exit 2
  end
  if kind == :self
    puts 'self', *rest
  else
    warn rest.first if rest.first
    puts 'bytecode'
  end
end
