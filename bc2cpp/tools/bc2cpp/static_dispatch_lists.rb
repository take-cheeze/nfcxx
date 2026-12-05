# frozen_string_literal: true

# STATIC_DISPATCH_LISTS: the names the closed-list proof (static_dispatch_registrations.rb) leaves out of the method
# tables, computed by `static_dispatch_registrations.rb --emit` and read back by every consumer. They used to be
# three committed files; those went stale after interleaved merges and conflicted in every PR that touched a list.
#
#   open           names safe in every bc2cpp build (Owner#name)
#   closed         the closed build's names, a superset of `open`
#   core_excluded  core ROM method-table entries the closed build leaves out at compile time (MtClass#name)
#   core_left_out  core run-time registrations the closed build removes (Owner#name)
#   engine_rom     engine ROM method-table entries the closed build leaves out at compile time (Owner#name), a subset
#                  of `closed`
#   frame_free     the natives (Owner#name) the closed build calls without a frame (native_frame_use.rb); not a proof
#                  about names, so it is no part of the fixed point and a file without it reads as empty
#   frame_free_fns the C functions of those natives, by name (FRAME_FREE_FLAG: the exclusion header flags their ROM
#                  entries). A file without it reads as empty
#   frame_free_ram the `frame_free` keys some run-time registration gives (FRAME_FREE_FLAG marks only those at run
#                  time). A file without it reads as empty
#   ctor_rows      `initialize`/`initialize_copy` entries the closed build keeps as constructor rows (Owner#name; CTOR_ROWS
#                  in static_dispatch_registrations.rb): the native ones are also in `engine_rom`, the compiled ones stay
#                  registered as rows of their generated table
#   core_rows      core ROM method-table entries the closed build keeps as rows only proven-receiver calls find
#                  (MtClass#name; CORE_ROWS, core_rows.rb); none of them is in `core_excluded`. A file without it
#                  reads as empty
#   engine_rows    engine entries the closed build keeps as rows (Owner#name; ENGINE_ROWS in
#                  static_dispatch_registrations.rb): compiled ones in their generated table, native ROM ones through the
#                  exclusion header (2). Only proven-receiver calls and the funcall family find them. A file without it
#                  reads as empty
#   core_undef_left_out  core undef entries (mrb_undef_*) the closed build removes after init (Owner#name;
#                  UNDEF_LEFT_OUT, CoreNativeCandidates.undef_candidates). A file without it reads as empty
#   unmade_classes the classes no instance of which the closed build ever makes (CORE_FIBER_FREE, core_fiber_free.rb:
#                  Fiber, whose absence drops the resumable variants). A file without it reads as empty
#   class_reach    the `core_excluded` and `core_left_out` keys whose names only owner calls of other owners spell
#                  (CLASS_REACH, class_reach.rb); a CLASS_REACH_VERIFY build stubs them. A file without it reads as empty
#   respond_to_names  every name a respond_to? of the world can be asked about (RESPOND_TO_NAMES,
#                  static_dispatch_respond_to_names.rb). Absent when unproven, which reads as nil: any name may be asked
#
# `world` (LISTS_WORLD, lists_world.rb) names the one build the closed-only parts were proven for; a file without it
# is the closed build's.
#
# The file named by BC2CPP_STATIC_DISPATCH_LISTS is JSON. Its `digest` is the digest of the proof's inputs, which
# verify_current! compares with the tree. 'none' stands for empty lists: the proof's own first pass, and fixtures
# that are not the engine.
require 'json'
require 'set'

module StaticDispatchLists
  PATH_ENV = 'BC2CPP_STATIC_DISPATCH_LISTS'
  KEYS = %w[open closed core_excluded core_left_out engine_rom ctor_rows core_rows frame_free frame_free_fns frame_free_ram
            core_undef_left_out engine_rows unmade_classes class_reach].freeze
  REQUIRED_KEYS = (KEYS - %w[frame_free frame_free_fns frame_free_ram core_rows core_undef_left_out engine_rows unmade_classes
                             class_reach]).freeze

  class Missing < StandardError; end

  Lists = Struct.new(:open, :closed, :core_excluded, :core_left_out, :engine_rom, :ctor_rows, :core_rows, :frame_free,
                     :frame_free_fns, :frame_free_ram, :core_undef_left_out, :engine_rows, :unmade_classes, :class_reach,
                     :respond_to_names, :digest, :world,
                     keyword_init: true) do
    # mruby's Struct.new forwards keyword-init values as a positional Hash.
    def initialize(kwargs = {})
      super(kwargs)
      self.frame_free ||= Set.new.freeze
      self.frame_free_fns ||= Set.new.freeze
      self.frame_free_ram ||= Set.new.freeze
      self.core_rows ||= Set.new.freeze
      self.core_undef_left_out ||= Set.new.freeze
      self.engine_rows ||= Set.new.freeze
      self.unmade_classes ||= Set.new.freeze
      self.class_reach ||= Set.new.freeze
      self.world ||= 'closed'
    end

    # Whether `build_name` is the build these lists' closed-only parts were proven for (LISTS_WORLD).
    def closed_for?(build_name)
      build_name.to_s == world
    end

    # Only the world's build drops the closed-only names.
    def for_build(build_name)
      closed_for?(build_name) ? closed : open
    end
  end

  EMPTY = Lists.new(open: Set.new.freeze, closed: Set.new.freeze, core_excluded: Set.new.freeze,
                    core_left_out: Set.new.freeze, engine_rom: Set.new.freeze, ctor_rows: Set.new.freeze,
                    core_rows: Set.new.freeze, frame_free: Set.new.freeze, frame_free_fns: Set.new.freeze, frame_free_ram: Set.new.freeze,
                    core_undef_left_out: Set.new.freeze,
                    engine_rows: Set.new.freeze, unmade_classes: Set.new.freeze, class_reach: Set.new.freeze, digest: 'none').freeze

  module_function

  def parse(text)
    data = JSON.parse(text)
    missing = REQUIRED_KEYS - data.keys
    raise Missing, "static dispatch lists lack #{missing.join(', ')}" unless missing.empty?

    Lists.new(**KEYS.to_h { |key| [key.to_sym, data.fetch(key, []).to_set.freeze] }, digest: data['digest'].to_s,
              world: data.fetch('world', 'closed').to_s, respond_to_names: data['respond_to_names']&.to_set&.freeze).freeze
  end

  # Whether this run's build takes the closed-only parts of its lists (LISTS_WORLD: the build they were proven for).
  def closed_build?(build_name = ENV['BC2CPP_BUILD_NAME'], env: ENV)
    current(env: env).closed_for?(build_name)
  end

  def dump(lists)
    world = lists.world == 'closed' ? {} : { 'world' => lists.world }
    names = lists.respond_to_names ? { 'respond_to_names' => lists.respond_to_names.to_a.sort } : {}
    JSON.pretty_generate('digest' => lists.digest, **world, **KEYS.to_h { |key| [key, lists.public_send(key).to_a.sort] }, **names) + "\n"
  end

  # The lists a run uses. `required` is true for a real gem build, which must never run without the proof's output:
  # silently registering everything (or leaving everything out) would ship a different method table than the one the
  # proof was run for. Anything else without a path (a check's fixture) gets empty lists.
  def current(required: false, env: ENV)
    path = env[PATH_ENV]
    if path.nil? || path.empty?
      raise Missing, "#{PATH_ENV} is not set; run `ruby tools/bc2cpp/static_dispatch_registrations.rb --emit DIR`" if required

      return EMPTY
    end
    return EMPTY if path == 'none'

    @cache ||= {}
    @cache[path] ||= begin
      raise Missing, "#{PATH_ENV}=#{path} does not exist" unless File.file?(path)

      parse(File.read(path))
    end
  end

  # A file computed from other sources than the tree being built is stale: refuse it, whatever the build would
  # otherwise do with it. 'none' has no digest to compare. Loads the proof only here, so a consumer that does not
  # check (a generator run, which trusts its caller) does not pay for it.
  # BC2CPP_LISTS_REUSE=1 (local iteration only, see static_dispatch_lists.bash) takes the lists as they are.
  def verify_current!(lists, repo_root)
    return if lists.equal?(EMPTY)
    return if ENV['BC2CPP_LISTS_REUSE'] == '1'

    require_relative 'static_dispatch_registrations'
    # The digest of the world the file was proven for (LISTS_WORLD), whatever this run's BC2CPP_LISTS_WORLD.
    now = ListsWorld.use(lists.world) { StaticDispatchRegistrations.inputs_digest(repo_root) }
    return if now == lists.digest

    raise Missing, "#{ENV[PATH_ENV]} was computed for inputs #{lists.digest[0, 12]}, but this tree is #{now[0, 12]}; " \
                   'run scripts/bc2cpp/static_dispatch_lists.bash again'
  end

  def reset!
    @cache = nil
  end
end
