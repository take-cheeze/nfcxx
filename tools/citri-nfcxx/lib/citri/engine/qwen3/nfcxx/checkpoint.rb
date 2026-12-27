require 'json'
require_relative 'base'

class Citri::Engine::Qwen3::NFCXX
  # A Hugging Face checkpoint directory: its configuration, and where each tensor is in its safetensors files.
  class Checkpoint
    Entry = Struct.new(:path, :offset, :dtype, :shape)
    attr_reader :dir, :config, :tensors

    def initialize(dir)
      @dir = dir
      @config = json('config.json') or raise ArgumentError, "#{dir} has no config.json"
      type = @config['model_type']
      raise ArgumentError, "expected a qwen3 checkpoint, not #{type}" unless type == 'qwen3'
      raise ArgumentError, 'rope_scaling is not supported' if @config['rope_scaling'] || rope['rope_type'].to_s !~ /\A(default)?\z/
      raise ArgumentError, 'attention biases are not supported' if @config['attention_bias']
      raise ArgumentError, 'sliding windows are not supported' if @config['use_sliding_window']
      raise ArgumentError, "hidden_act #{@config['hidden_act']} is not supported" unless @config.fetch('hidden_act', 'silu') == 'silu'
      index = json('model.safetensors.index.json')
      files = index ? index.fetch('weight_map').values.uniq : ['model.safetensors']
      @tensors = files.map { |f| Checkpoint.read(File.join(dir, f)) }.reduce(:merge)
    end

    def json(name)
      path = File.join(@dir, name)
      JSON.parse(File.read(path, encoding: 'UTF-8')) if File.file?(path)
    end

    def rope = @config['rope_parameters'] || {}
    def rope_theta = Float(@config['rope_theta'] || rope['rope_theta'] || 10_000)

    # The token ids that end an answer
    def stops
      [@config['eos_token_id'], (json('generation_config.json') || {})['eos_token_id']].flatten.compact.uniq
    end

    def fetch(name) = @tensors.fetch(name) { raise ArgumentError, "the checkpoint has no #{name}" }

    # The header of a safetensors file: its length, then JSON. The tensors follow.
    def self.read(path)
      raise ArgumentError, "#{path} is not there" unless File.file?(path)
      File.open(path, 'rb') do |io|
        size = io.read(8).to_s.unpack1('Q<')
        raise ArgumentError, "#{path} is not a safetensors file" unless size && size <= io.size - 8
        header = JSON.parse(io.read(size))
        header.delete('__metadata__')
        header.transform_values { |t| Entry.new(path, 8 + size + t['data_offsets'][0], t['dtype'], t['shape']) }
      end
    rescue JSON::ParserError
      raise ArgumentError, "#{path} is not a safetensors file"
    end
  end
end
