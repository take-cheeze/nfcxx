require 'fiddle'
require_relative 'checkpoint'

class Citri::Engine::Qwen3::NFCXX
  # The compiled engine (src/), through its C API.
  class Native
    LIBRARY = ENV['NFCLLM_LIBRARY'] || File.expand_path('../../../../../build/libnfcllm.so', __dir__)
    DTYPES = {'BF16' => 0, 'F16' => 1, 'F32' => 2}.freeze
    # In the order of Slot in src/engine.cu
    LAYER = %w[input_layernorm self_attn.q_proj self_attn.k_proj self_attn.v_proj self_attn.o_proj post_attention_layernorm
               mlp.gate_proj mlp.up_proj mlp.down_proj self_attn.q_norm self_attn.k_norm].freeze

    def self.functions
      @functions ||= begin
        raise ArgumentError, "#{LIBRARY} is not built (run build.sh)" unless File.file?(LIBRARY)
        # The runtime has the names of libcudart: a process that also has CUDA must not mix the two
        lib = Fiddle::Handle.new(LIBRARY, Fiddle::RTLD_NOW | 8)   # RTLD_DEEPBIND
        p, i, l, d = Fiddle::TYPE_VOIDP, Fiddle::TYPE_INT, Fiddle::TYPE_LONG_LONG, Fiddle::TYPE_DOUBLE
        {open: [[p, d, d], p], load: [[p, i, i, p, l, i, i, i], i], eval: [[p, p, i, i, p], i],
         top: [[p, i, p, i, d, d, i, p, p], i], error: [[p], p],
         close: [[p], Fiddle::TYPE_VOID]}.to_h { |name, (args, ret)| [name, Fiddle::Function.new(lib["nfcllm_#{name}"], args, ret)] }
      end
    end

    # The ids and the values of the k largest logits (packed floats), after the penalties for the recent tokens; the largest first
    def self.top(logits, k, recent: [], presence: 0.0, repetition: 1.0)
      ids, values = "\0" * (4 * k), "\0" * (4 * k)
      n = functions.fetch(:top).call(logits, logits.bytesize / 4, recent.pack('l*'), recent.size, presence, repetition, k, ids, values)
      [ids.unpack("l#{n}"), values.unpack("f#{n}")]
    end

    attr_reader :vocab

    def initialize(checkpoint, context:, batch:, bits:, head_bits:)
      c = checkpoint.config
      heads = c.fetch('num_attention_heads')
      @vocab = c.fetch('vocab_size')
      sizes = [c.fetch('hidden_size'), c.fetch('num_hidden_layers'), heads, c['num_key_value_heads'] || heads,
               c['head_dim'] || c.fetch('hidden_size') / heads, c.fetch('intermediate_size'), @vocab, context, batch, bits, head_bits]
      @model = call(:open, sizes.pack('l*'), Float(c.fetch('rms_norm_eps', 1e-6)), checkpoint.rope_theta)
      check
      embedding = checkpoint.fetch('model.embed_tokens.weight')
      load(-1, 0, embedding)
      load(-1, 1, checkpoint.fetch('model.norm.weight'))
      load(-1, 2, c['tie_word_embeddings'] ? embedding : checkpoint.fetch('lm_head.weight'))
      sizes[1].times { |n| LAYER.each_with_index { |name, slot| load(n, slot, checkpoint.fetch("model.layers.#{n}.#{name}.weight")) } }
    rescue StandardError
      close
      raise
    end

    # Runs ids at position pos and on; returns the logits of the last one as packed floats, or nil without logits.
    def eval(ids, pos, logits: true)
      out = Fiddle::Pointer.malloc(@vocab * 4, Fiddle::RUBY_FREE) if logits
      check if call(:eval, @model, ids.pack('l*'), ids.size, pos, out) != 0
      out && out[0, @vocab * 4]
    end

    def close
      call(:close, @model) if @model
      @model = nil
    end

    private

    def call(name, *args) = Native.functions.fetch(name).call(*args)

    def load(layer, slot, t)
      dtype = DTYPES[t.dtype] or raise ArgumentError, "weights of type #{t.dtype} are not supported"
      rows, cols = t.shape.size == 1 ? [1, t.shape[0]] : t.shape
      check if call(:load, @model, layer, slot, t.path, t.offset, dtype, rows, cols) != 0
    end

    def check
      message = call(:error, @model)
      raise "nfcllm: #{message}" unless message.null?
    end
  end
end
