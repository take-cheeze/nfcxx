# frozen_string_literal: true

# CRuby boot discovery. Observe compilation rather than wrapping require_relative: a wrapper changes its caller's
# directory. script_compiled also observes autoload, load and generated eval code. This is an observed world, not a
# proof of closure; a compiled script may fail while executing, and unused autoloads remain unvisited.

module WorldDiscovery
  # The class or instance a string eval runs in. A class_eval, module_eval or instance_eval call is reported by a TracePoint
  # on c_call and c_return with its receiver and call site, and a string compiled at that call site is the one it evaluates.
  # A wrapper method would not do: a Ruby frame between the caller and class_eval hides the caller's local variables from the
  # string, which class_eval gives it.
  EVAL_CALLS = %i[class_eval module_eval instance_eval].freeze

  # The name of a class_eval-style call's receiver, read through the C methods: a Ruby name or inspect of a model class runs its
  # code in the middle of the boot (ActiveRecord's table_name), which must not happen here.
  def self.receiver_name(receiver)
    if Module === receiver
      Module.instance_method(:name).bind_call(receiver) || Module.instance_method(:to_s).bind_call(receiver)
    else
      klass = Kernel.instance_method(:class).bind_call(receiver) rescue nil
      klass && Module.instance_method(:name).bind_call(klass)
    end
  end

  # What an anonymous class or module finds a constant in, besides Object: the names of its ancestors, and the constants of those that
  # have no name (itself among them). nil for one with a name, and for an object.
  def self.anonymous_scope(receiver)
    return unless Module === receiver && Module.instance_method(:name).bind_call(receiver).nil?

    named, unnamed = Module.instance_method(:ancestors).bind_call(receiver).partition { |mod| Module.instance_method(:name).bind_call(mod) }
    { 'ancestors' => named.map { |mod| Module.instance_method(:name).bind_call(mod) },
      'constants' => unnamed.flat_map { |mod| Module.instance_method(:constants).bind_call(mod, false) }.map(&:to_s).uniq }
  end

  # Where a file's load began: the file whose top level (its class and module bodies included) was running, and the lines of the
  # statements it was at, the outermost first (`module A` at 3, a constant that autoloads at 9: [3, 9]). A closed program's source
  # list cuts the file there. nil for the first load.
  TOP_LEVEL = /\A(?:(?:block|rescue|ensure)(?: \(\d+ levels\))? in )?<(?:top \(required\)|main|class:.*|module:.*)>\z/m
  def self.load_site(locations)
    at = locations.index { |l| TOP_LEVEL.match?(l.label) } or return
    path = locations[at].absolute_path || locations[at].path
    lines = []
    locations[at..].each do |l|
      break if (l.absolute_path || l.path) != path

      lines.unshift(l.lineno) if TOP_LEVEL.match?(l.label)
      break if l.label == '<top (required)>' || l.label == '<main>'
    end
    { 'path' => path, 'lines' => lines }
  end

  # The two TracePoints of an observation, disabled; each compilation is added to EVENTS, a generated one with its text. Core Ruby
  # only: it runs before the recorder's own libraries are loaded.
  def self.traces(events)
    # the class_eval-style calls in progress, innermost last: a string compiled at a call's site is its string
    eval_calls = []
    calls = TracePoint.new(:c_call, :c_return) do |event|
      next unless EVAL_CALLS.include?(event.method_id)
      if event.event == :c_call
        eval_calls << { 'method' => event.method_id, 'path' => event.path, 'line' => event.lineno,
                        'receiver' => receiver_name(event.self), 'receiver_kind' => event.method_id == :instance_eval ? 'instance' : 'module',
                        'receiver_scope' => anonymous_scope(event.self) }
      elsif eval_calls.last && eval_calls.last['method'] == event.method_id
        eval_calls.pop
      end
    end
    trace = TracePoint.new(:script_compiled) do |event|
      seq = event.instruction_sequence
      generated = event.eval_script
      # the class_eval-style call whose site compiled this string (the call's own file and line)
      call = generated && eval_calls.last
      call = nil unless call && call['path'] == event.path && call['line'] == event.lineno
      events << {
        'kind' => generated ? 'eval' : 'file',
        'path' => seq.absolute_path || seq.path,
        'caller' => event.path,
        'line' => event.lineno,
        'text' => generated,
        'within' => generated ? nil : load_site(caller_locations),
        'receiver' => call && call['receiver'],
        'receiver_kind' => call && call['receiver_kind'],
        'receiver_scope' => call && call['receiver_scope']
      }.compact
    end
    [calls, trace]
  end

  # The strings the recorder's own libraries evaluate as they load. The world uses these libraries too (a boot's `require 'json'`
  # finds it loaded), so without this record the manifest would lack code the world runs.
  RECORDER_EVENTS = []
  own = traces(RECORDER_EVENTS)
  own.each(&:enable)
  require 'json'
  require 'digest'
  Digest::SHA256 # loaded when first named
  require 'rbconfig'
  require 'fileutils'
  own.reverse_each(&:disable)

  class Recorder
    def initialize(root:, entry:, output:, pin: nil, overlay: nil, probe: nil)
      @root = File.realpath(root)
      @entry = File.expand_path(entry, @root)
      raise ArgumentError, 'entry must be inside the world root' unless @entry.start_with?(@root + '/')

      @output = File.expand_path(output)
      @pin = pin
      @overlay = overlay && File.expand_path(overlay)
      # a script that uses what the entry booted (a request to its application), so that the code only a use generates or loads
      # is recorded too. Its own compilation is not part of the world.
      @probe = probe && File.realpath(probe)
      @events = []
      # The text of every eval-generated compilation, one file per SHA-256 (eval-sources/ next to the manifest): the
      # closed world compiles these statically in place of the eval.
      @eval_dir = File.join(File.dirname(@output), 'eval-sources')
      @missing = []
      @initial_load_path = $LOAD_PATH.dup
      @environment = %w[RAILS_ENV RACK_ENV LOAD_PLUGINS DISABLE_BOOTSNAP BUNDLE_WITH BUNDLE_WITHOUT BUNDLE_FROZEN BUNDLE_GEMFILE BUNDLE_PATH GEM_HOME GEM_PATH LD_LIBRARY_PATH DISCOURSE_REDIS_HOST DISCOURSE_REDIS_PORT DISCOURSE_MESSAGE_BUS_REDIS_HOST DISCOURSE_MESSAGE_BUS_REDIS_PORT DISCOURSE_DB_HOST DISCOURSE_DB_PORT DISCOURSE_DB_NAME].to_h do |key|
        [key, ENV[key]]
      end
      @inputs = inputs
      @baseline = $LOADED_FEATURES.dup
    end

    def run
      completed = false
      failure = nil
      calls, trace = WorldDiscovery.traces(@events)
      # the features a require could not load (an optional extension or gem: `require 'x' rescue LoadError`)
      absent = TracePoint.new(:raise) do |event|
        error = event.raised_exception
        @missing << error.path if error.is_a?(LoadError) && error.path.is_a?(String) && !@missing.include?(error.path)
      end
      begin
        Dir.chdir(@root) do
          calls.enable
          trace.enable
          absent.enable
          load @entry
          load @probe if @probe
          completed = true
        end
      rescue Exception => error # Preserve LoadError, SyntaxError, SystemExit and the original process failure.
        failure = { 'class' => error.class.name, 'message' => error.message }
        failure['status'] = error.status if error.is_a?(SystemExit)
        raise
      ensure
        absent.disable
        trace.disable
        calls.disable
        @events.reject! { |event| event['path'] == @probe || (event['kind'] == 'eval' && event['caller'] == @probe) } if @probe
        write_manifest(completed, failure)
      end
    end

    private

    # The method table of the world once the entry has returned: every class and module that is loaded, with its instance and
    # singleton methods, each with its visibility, arity and where it was defined. The names and locations are read through the
    # C methods of Module and UnboundMethod (no model code runs). A method an eval defined has an eval location, "(eval at
    # <file>:<line>)" (the caller's file and line), so the eval's record in compilations links to it.
    def method_table
      instance_names = Module.instance_method(:instance_methods)
      private_names = Module.instance_method(:private_instance_methods)
      singleton_names = Module.instance_method(:singleton_methods)
      unbound_method = Module.instance_method(:instance_method)
      bound_method = Kernel.instance_method(:method)
      unbound_location = UnboundMethod.instance_method(:source_location)
      unbound_arity = UnboundMethod.instance_method(:arity)
      owners = []
      # a singleton class of an object is reached through the object's singleton methods, and its name carries an address
      ObjectSpace.each_object(Module) { |mod| owners << mod unless Module.instance_method(:singleton_class?).bind_call(mod) }
      rows = []
      owners.each do |mod|
        named = WorldDiscovery.receiver_name(mod)
        owner = named
        private_now = private_names.bind_call(mod, false).map(&:to_sym)
        entries = instance_names.bind_call(mod, false).map { |name| [false, name.to_sym] }
        entries += private_now.map { |name| [false, name] }
        entries += singleton_names.bind_call(mod, false).map { |name| [true, name.to_sym] }
        entries.each do |singleton, name|
          begin
            method = singleton ? bound_method.bind_call(mod, name) : unbound_method.bind_call(mod, name)
          rescue NameError
            next
          end
          location = unbound_location.bind_call(method.respond_to?(:unbind) ? method.unbind : method)
          rows << {
            'owner' => owner,
            'anonymous' => owner.nil? || owner.start_with?('#<'),
            'owner_named' => named,
            'singleton' => singleton,
            'name' => name.to_s,
            'visibility' => private_now.include?(name) ? 'private' : 'public',
            'arity' => unbound_arity.bind_call(method.respond_to?(:unbind) ? method.unbind : method),
            'location' => location && [logical(location[0]), location[1]]
          }
        end
      end
      # An anonymous class or module has no name, and its inspect carries an address that differs between runs. It is named by
      # the digest of its own methods (their names, visibility and locations), which the same boot reproduces.
      rows.group_by { |row| row['owner_named'] }.each do |named, group|
        next unless named.nil? || named.start_with?('#<')
        digest = Digest::SHA256.hexdigest(group.map { |row| [row['singleton'], row['name'], row['visibility'], row['location']].inspect }.sort.join("\n"))
        group.each { |row| row['owner'] = "#<anonymous #{digest[0, 16]}>" }
      end
      rows.each { |row| row.delete('owner_named') }
      rows.sort_by { |row| [row['owner'].to_s, row['singleton'] ? 1 : 0, row['name']] }
    end

    # The ancestors of each named class or module (its own name first, then the modules it includes and its superclasses, in
    # method-resolution order), so a send with an implicit receiver can be matched to the method its owner inherits. An
    # anonymous ancestor has no name, so it is left out.
    def owner_ancestors
      ancestors_of = Module.instance_method(:ancestors)
      named = []
      ObjectSpace.each_object(Module) { |mod| named << mod unless Module.instance_method(:singleton_class?).bind_call(mod) }
      rows = named.map do |mod|
        name = WorldDiscovery.receiver_name(mod)
        next if name.nil? || name.start_with?('#<')
        chain = ancestors_of.bind_call(mod).map { |ancestor| WorldDiscovery.receiver_name(ancestor) }.compact.reject { |n| n.start_with?('#<') }
        # the singleton class's ancestors: the class methods the class inherits (the singleton classes of its superclasses,
        # and the modules it extends). A singleton class of a named class is named by its attached class, not by its inspect.
        singleton = Kernel.instance_method(:singleton_class).bind_call(mod)
        singleton_chain = ancestors_of.bind_call(singleton).map do |ancestor|
          if Module.instance_method(:singleton_class?).bind_call(ancestor)
            attached = Class.instance_method(:attached_object).bind_call(ancestor) rescue nil
            next nil unless Module === attached
            WorldDiscovery.receiver_name(attached)
          else
            WorldDiscovery.receiver_name(ancestor)
          end
        end.compact.reject { |n| n.start_with?('#<') }
        { 'owner' => name, 'ancestors' => chain, 'singleton_ancestors' => singleton_chain }
      end
      rows.compact.sort_by { |row| row['owner'] }
    end

    def logical(path)
      return path unless path && path.start_with?('/')
      mappings = [[@root, '$WORLD']]
      if defined?(Gem)
        Gem.loaded_specs.each_value { |spec| mappings << [spec.full_gem_path, "$GEM/#{spec.full_name}"] }
      end
      %w[rubylibdir rubyarchdir archdir].each do |key|
        mappings << [RbConfig::CONFIG[key], "$RUBY/#{key}"] if RbConfig::CONFIG[key]
      end
      mappings.sort_by { |prefix, _| -prefix.length }.each do |prefix, replacement|
        return replacement + path.delete_prefix(prefix) if path == prefix || path.start_with?(prefix + '/')
      end
      path
    end

    def file_record(path)
      record = { 'path' => logical(path) }
      record['sha256'] = Digest::SHA256.file(path).hexdigest if File.file?(path)
      record['kind'] = path.end_with?('.rb') ? 'ruby' : 'native_or_other'
      record
    end

    def inputs
      paths = %w[Gemfile Gemfile.lock .ruby-version db/schema.rb].map { |name| File.join(@root, name) }
      paths += Dir.glob(File.join(@root, 'config', '**', '*')).select { |path| File.file?(path) }
      paths += Dir.glob(File.join(@root, 'plugins', '*', '{plugin.rb,register_provider.rb,Gemfile,Gemfile.lock}'))
      paths.select { |path| File.file?(path) }.uniq.sort.map { |path| file_record(path) }
    end

    # The manifest's rows of the events: a generated text goes to a file named by its SHA-256
    def compilations(events)
      events.each_with_index.map do |event, index|
        row = event.reject { |key, _| key == 'text' }
        if (text = event['text'])
          sha = Digest::SHA256.hexdigest(text)
          FileUtils.mkdir_p(@eval_dir)
          target = File.join(@eval_dir, "#{sha}.rb")
          File.binwrite(target, text) unless File.exist?(target)
          row.merge!('source_sha256' => sha, 'source_bytes' => text.bytesize, 'source' => "eval-sources/#{sha}.rb")
        end
        row['within'] = row['within'].merge('path' => logical(row['within']['path'])) if row['within']
        row.merge('order' => index, 'path' => logical(event['path']), 'caller' => logical(event['caller']))
      end
    end

    def write_manifest(completed, failure)
      events = compilations(@events)
      features = ($LOADED_FEATURES - @baseline).map { |path| file_record(path) }
      scripts = @events.select { |event| event['kind'] == 'file' }.map { |event| event['path'] }.uniq
      gems = defined?(Gem) ? Gem.loaded_specs.values.sort_by(&:name).map do |spec|
        { 'name' => spec.name, 'version' => spec.version.to_s, 'platform' => spec.platform.to_s }
      end : []
      activated = if defined?(Discourse) && Discourse.instance_variable_defined?(:@plugins)
        Discourse.instance_variable_get(:@plugins).map do |plugin|
          { 'name' => plugin.name, 'path' => logical(plugin.path) }
        end
      else
        []
      end
      manifest = {
        'format' => 'nfcxx-observed-world-v1',
        'closed_world' => false,
        'entry_returned' => completed,
        'failure' => failure,
        'root' => @root,
        'entry' => logical(@entry),
        'probe' => @probe && Digest::SHA256.file(@probe).hexdigest,
        'pin' => @pin,
        'ruby' => { 'engine' => RUBY_ENGINE, 'version' => RUBY_VERSION, 'platform' => RUBY_PLATFORM, 'description' => RUBY_DESCRIPTION },
        'environment' => @environment,
        'inputs' => @inputs,
        'overlays' => @overlay ? Dir.glob(File.join(@overlay, '*.patch')).sort.map do |path|
          { 'name' => File.basename(path), 'sha256' => Digest::SHA256.file(path).hexdigest }
        end : [],
        'gems' => gems,
        'activated_plugins' => activated,
        'load_path' => @initial_load_path.map { |path| logical(path) },
        'final_load_path' => $LOAD_PATH.map { |path| logical(path) },
        'recorder_features' => @baseline.map { |path| file_record(path) },
        'recorder_compilations' => compilations(RECORDER_EVENTS.select { |event| event['kind'] == 'eval' }),
        'loaded_features' => features,
        # (one that raised and loaded later, once rubygems had activated its gem, is not missing)
        'missing_features' => @missing.reject { |m| $LOADED_FEATURES.any? { |f| f.end_with?("/#{m}.rb", "/#{m}.so", "/#{m}") } }.map { |path| logical(path) },
        'scripts' => scripts.map { |path| file_record(path) },
        'compilations' => events,
        'methods' => completed ? method_table : [],
        'owner_ancestors' => completed ? owner_ancestors : []
      }
      FileUtils.mkdir_p(File.dirname(@output))
      temporary = "#{@output}.#{Process.pid}.tmp"
      begin
        File.write(temporary, JSON.pretty_generate(manifest) + "\n")
        File.rename(temporary, @output)
      ensure
        File.delete(temporary) if File.exist?(temporary)
      end
    end
  end
end
