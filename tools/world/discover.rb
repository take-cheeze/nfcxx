# frozen_string_literal: true

# CRuby boot discovery. Observe compilation rather than wrapping require_relative: a wrapper changes its caller's
# directory. script_compiled also observes autoload, load and generated eval code. This is an observed world, not a
# proof of closure; a compiled script may fail while executing, and unused autoloads remain unvisited.
require 'json'
require 'digest'
require 'rbconfig'
require 'fileutils'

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

  class Recorder
    def initialize(root:, entry:, output:, pin: nil, overlay: nil)
      @root = File.realpath(root)
      @entry = File.expand_path(entry, @root)
      raise ArgumentError, 'entry must be inside the world root' unless @entry.start_with?(@root + '/')

      @output = File.expand_path(output)
      @pin = pin
      @overlay = overlay && File.expand_path(overlay)
      @events = []
      # The text of every eval-generated compilation, one file per SHA-256 (eval-sources/ next to the manifest): the
      # closed world compiles these statically in place of the eval.
      @eval_dir = File.join(File.dirname(@output), 'eval-sources')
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
      # the class_eval-style calls in progress, innermost last: a string compiled at a call's site is its string
      eval_calls = []
      calls = TracePoint.new(:c_call, :c_return) do |event|
        next unless EVAL_CALLS.include?(event.method_id)
        if event.event == :c_call
          eval_calls << { 'method' => event.method_id, 'path' => event.path, 'line' => event.lineno,
                          'receiver' => WorldDiscovery.receiver_name(event.self), 'receiver_kind' => event.method_id == :instance_eval ? 'instance' : 'module' }
        elsif eval_calls.last && eval_calls.last['method'] == event.method_id
          eval_calls.pop
        end
      end
      trace = TracePoint.new(:script_compiled) do |event|
        seq = event.instruction_sequence
        generated = event.eval_script
        sha = generated && Digest::SHA256.hexdigest(generated)
        if generated
          FileUtils.mkdir_p(@eval_dir)
          target = File.join(@eval_dir, "#{sha}.rb")
          File.binwrite(target, generated) unless File.exist?(target)
        end
        # the class_eval-style call whose site compiled this string (the call's own file and line)
        call = generated && eval_calls.last
        call = nil unless call && call['path'] == event.path && call['line'] == event.lineno
        @events << {
          'kind' => generated ? 'eval' : 'file',
          'path' => seq.absolute_path || seq.path,
          'caller' => event.path,
          'line' => event.lineno,
          'source_sha256' => sha,
          'source_bytes' => generated && generated.bytesize,
          'source' => generated && "eval-sources/#{sha}.rb",
          'receiver' => call && call['receiver'],
          'receiver_kind' => call && call['receiver_kind']
        }.compact
      end
      begin
        Dir.chdir(@root) do
          calls.enable
          trace.enable
          load @entry
          completed = true
        end
      rescue Exception => error # Preserve LoadError, SyntaxError, SystemExit and the original process failure.
        failure = { 'class' => error.class.name, 'message' => error.message }
        failure['status'] = error.status if error.is_a?(SystemExit)
        raise
      ensure
        trace.disable
        calls.disable
        write_manifest(completed, failure)
      end
    end

    private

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

    def write_manifest(completed, failure)
      events = @events.each_with_index.map do |event, index|
        event.merge('order' => index, 'path' => logical(event['path']), 'caller' => logical(event['caller']))
      end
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
        'loaded_features' => features,
        'scripts' => scripts.map { |path| file_record(path) },
        'compilations' => events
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
