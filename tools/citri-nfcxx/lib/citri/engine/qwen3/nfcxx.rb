require 'citri/open_ai'
require 'citri/hf_cache'
require_relative 'nfcxx/base'
require_relative 'nfcxx/checkpoint'
require_relative 'nfcxx/native'
require_relative 'nfcxx/tokenizer'
require_relative 'nfcxx/sampling'
require_relative 'nfcxx/chat'

class Citri::Engine::Qwen3::NFCXX
  include Citri::OpenAI

  DEFAULT_MODEL = 'Qwen/Qwen3-1.7B'.freeze

  def self.valid_options
    {
      '-m, --model SPEC' => "Checkpoint directory, or a Hugging Face repository (default #{DEFAULT_MODEL})",
      '--context-size N' => 'Context capacity in tokens (default 8192)',
      '--prefill-batch N' => 'Prompt batch width (default 32)',
      '--bits N' => 'Bits of the layers\' weights: 4 (default) or 8',
      '--head-bits N' => 'Bits of the output matrix\'s weights: 8 (default) or 4',
      '--disable-thinking' => 'Answer without reasoning',
      '--model-id NAME' => 'Model ID reported by the API',
      '--max-output-tokens N' => 'Output token cap (default remaining context)',
      '--seed N' => 'Sampling seed (default random per request)',
      '--temperature N' => 'Sampling temperature (default 0.6, or 0.7 without reasoning)',
      '--top-p P' => 'Nucleus probability (default 0.95, or 0.8 without reasoning)',
      '--top-k K' => 'Candidate count (default 20)',
      '--min-p P' => 'Minimum probability relative to the most likely token (default 0)',
      '--presence-penalty N' => 'Presence penalty (default 0)',
      '--repetition-penalty N' => 'Repetition penalty (default 1)'
    }
  end

  attr_reader :model_id, :context_size, :default_seed, :max_output_tokens

  def initialize(model: DEFAULT_MODEL, context_size: 8192, prefill_batch: 32, bits: 4, head_bits: 8, thinking: true, model_id: nil,
                 max_output_tokens: nil, seed: nil, **sampling)
    unknown = sampling.keys - %i[temperature top_p top_k min_p presence_penalty repetition_penalty]
    raise ArgumentError, "unknown option: --#{unknown[0].to_s.tr('_', '-')}" unless unknown.empty?
    @context_size = integer('context-size', context_size, 1..1_000_000)
    @default_seed = integer('seed', seed) if seed
    @max_output_tokens = integer('max-output-tokens', max_output_tokens, 1..) if max_output_tokens
    @thinking = thinking
    @sampling = sampling.to_h { |k, v| [k, k == :top_k ? integer('top-k', v) : Float(v)] }
    Sampling.new(**@sampling)
    batch = integer('prefill-batch', prefill_batch, 1..512)
    widths = [integer('bits', bits), integer('head-bits', head_bits)]
    raise ArgumentError, 'bits and head-bits must be 4 or 8' unless (widths - [4, 8]).empty?
    dir = File.directory?(model) ? model : download(model)
    checkpoint = Checkpoint.new(dir)
    longest = checkpoint.config['max_position_embeddings']
    raise ArgumentError, "context-size exceeds the model's maximum of #{longest}" if longest && @context_size > longest
    @model_id = model_id || (File.directory?(model) ? File.basename(File.expand_path(model)) : model)
    @tokenizer = Tokenizer.new(File.join(dir, 'tokenizer.json'))
    @stops = checkpoint.stops
    @native = Native.new(checkpoint, context: @context_size, batch: batch, bits: widths[0], head_bits: widths[1])
    @batch = batch
    @cached = []   # the tokens whose keys and values the device has
  end

  def close
    @native&.close
    @native = nil
  end

  def properties
    s = Sampling.new(thinking: @thinking, **@sampling)
    {modalities: {vision: false, audio: false, video: false},
     default_generation_settings: {n_ctx: @context_size, params: {
       seed: @default_seed || -1, n_predict: @max_output_tokens || -1, temperature: s.temperature, top_k: s.top_k, top_p: s.top_p,
       min_p: s.min_p, presence_penalty: s.presence_penalty, repeat_penalty: s.repetition_penalty
     }}}
  end

  Prepared = Struct.new(:ids, :sampling, :chat, :thinking) do
    def prompt_tokens = ids.size
  end

  def prepare(request)
    data = request.data
    thinking = @thinking
    if request.chat
      kwargs = data.fetch('chat_template_kwargs', {})
      raise ArgumentError, 'expected a chat_template_kwargs object' unless kwargs.is_a?(Hash)
      thinking = kwargs['enable_thinking'] != false if kwargs.key?('enable_thinking')
      thinking = !%w[none off].include?(data['reasoning_effort']) if data['reasoning_effort']
      chat = Chat.new(data['messages'], data['tools'] || [], data['tool_choice'] || 'auto')
      ids = chat.tokens(@tokenizer, thinking)
    else
      text = data['prompt']
      raise ArgumentError, 'expected a nonempty text prompt' unless text.is_a?(String) && !text.empty?
      ids = @tokenizer.encode(text)
    end
    options = @sampling.merge(request.sampling.reject { |k, _| k == :reasoning_temperature })
    Prepared.new(ids, Sampling.new(thinking: thinking, **options), chat, thinking)
  end

  def complete(prepared, request, limit, timings)
    chat = prepared.chat
    field = :content
    # Qwen3 writes <think> itself
    think, unthink, call, uncall = %w[<think> </think> <tool_call> </tool_call>].map { |s| @tokenizer.id(s) } if chat
    fresh = -> { Output.new(request.stops) { |s| yield field, s } }
    output = fresh.call
    skip = false      # the line breaks after <think> and </think> are not part of the text
    body = nil        # the text of a function call
    calls = 0
    generate(prepared, request, limit, timings) do |id|
      if body && id == uncall
        if (made = chat.parse_call(body.force_encoding('UTF-8').scrub))
          yield :tool_calls, [made.merge(index: calls)]
          calls += 1
        else
          return 'stop' unless output.write('<tool_call>'.b + body.b + '</tool_call>'.b)
        end
        body = nil
      elsif body then body << @tokenizer.piece(id)
      elsif chat && id == think && field == :content && timings.predicted_n == 1
        field = :reasoning_content
        skip = true
      elsif chat && id == unthink && field == :reasoning_content
        output.finish
        field = :content
        output = fresh.call
        skip = true
      elsif chat && id == call && field == :content && !chat.tools.empty?
        output.finish
        output = fresh.call
        body = +''.b
      else
        piece = @tokenizer.piece(id)
        piece = piece.sub(/\A\n+/n, '') if skip
        next if piece.empty?
        skip = false
        return 'stop' unless output.write(piece)
      end
    end
    return 'stop' if body && !output.write('<tool_call>'.b + body)
    output.finish
    return 'length' if timings.predicted_n == limit && !@ended
    calls.positive? ? 'tool_calls' : 'stop'
  end

  private

  # Yields each token of the answer. The keys and values stay on the device for the next request that starts with the same tokens.
  def generate(prepared, request, limit, timings)
    ids = prepared.ids
    kept = request.reuse ? @cached.zip(ids).take_while { |a, b| a == b }.size : 0
    kept = [kept, ids.size - 1].min   # the last token runs again, for its logits
    @cached = @cached.first(kept)
    timings.start_prompt(ids.size - kept, kept)
    logits = nil
    ids.drop(kept).each_slice(@batch) do |slice|
      logits = run(slice, @cached.size + slice.size == ids.size)
      timings.advance_prompt(slice.size)
    end
    timings.finish_prompt
    rng = Random.new(request.seed)
    recent = ids.last(Sampling::HISTORY)
    @ended = false
    limit.times do |n|
      id = prepared.sampling.sample(logits, rng, recent)
      timings.record_token
      return @ended = true if @stops.include?(id)
      yield id
      recent = (recent << id).last(Sampling::HISTORY)
      logits = run([id], true) if n + 1 < limit
    end
  end

  def run(ids, logits)
    at = @cached.size
    out = @native.eval(ids, at, logits: logits)
    @cached.concat(ids)
    out
  rescue StandardError
    @cached = []
    raise
  end

  def download(repo)
    raise ArgumentError, "#{repo} is neither a directory nor a repository" unless repo.match?(%r{\A[\w.-]+/[\w.-]+\z})
    files = %w[config.json generation_config.json tokenizer.json].map { |f| Citri::HFCache.fetch(repo, f) }
    begin
      index = Citri::HFCache.fetch(repo, 'model.safetensors.index.json')
      JSON.parse(File.read(index)).fetch('weight_map').values.uniq.each { |f| Citri::HFCache.fetch(repo, f) }
    rescue ArgumentError   # one file
      Citri::HFCache.fetch(repo, 'model.safetensors')
    end
    File.dirname(files[0])
  end

  def integer(name, value, range = nil)
    v = value.is_a?(Integer) ? value : Integer(value.to_s, 10)
    raise ArgumentError, "#{name} must be in #{range}" if range && !range.cover?(v)
    v
  rescue ArgumentError => e
    raise e.message.start_with?(name) ? e : ArgumentError.new("#{name} must be an integer")
  end
end
