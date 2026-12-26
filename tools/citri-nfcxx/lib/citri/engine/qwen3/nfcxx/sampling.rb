require_relative 'base'

class Citri::Engine::Qwen3::NFCXX
  # Picks a token from the logits. The defaults are the ones of Qwen3's model card.
  class Sampling
    HISTORY = 64
    attr_reader :temperature, :top_k, :top_p, :min_p, :presence_penalty, :repetition_penalty

    def initialize(thinking: true, temperature: nil, top_k: nil, top_p: nil, min_p: nil, presence_penalty: nil, repetition_penalty: nil)
      @temperature = Float(temperature || (thinking ? 0.6 : 0.7))
      @top_k = Integer(top_k || 20)
      @top_p = Float(top_p || (thinking ? 0.95 : 0.8))
      @min_p = Float(min_p || 0)
      @presence_penalty = Float(presence_penalty || 0)
      @repetition_penalty = Float(repetition_penalty || 1)
      raise ArgumentError, 'temperature must be finite and nonnegative' unless @temperature.finite? && @temperature >= 0
      raise ArgumentError, 'top-k must be between 1 and 1000' unless @top_k.between?(1, 1000)
      raise ArgumentError, 'top-p must be greater than 0 and at most 1' unless @top_p.positive? && @top_p <= 1
      raise ArgumentError, 'min-p must be between 0 and 1' unless @min_p.between?(0, 1)
      raise ArgumentError, 'presence penalty must be finite' unless @presence_penalty.finite?
      raise ArgumentError, 'repetition penalty must be finite and positive' unless @repetition_penalty.finite? && @repetition_penalty.positive?
    end

    # logits: packed floats; recent: the last tokens, for the penalties
    def sample(logits, rng, recent = [])
      values = logits.unpack('e*')
      unless @presence_penalty.zero? && @repetition_penalty == 1
        recent.last(HISTORY).uniq.each do |id|
          v = values[id]
          values[id] = (v.positive? ? v / @repetition_penalty : v * @repetition_penalty) - @presence_penalty
        end
      end
      return values.index(values.max) if @temperature.zero? || @top_k == 1
      floor = values.max(@top_k).last
      ids = values.each_index.select { |i| values[i] >= floor }.sort_by { |i| [-values[i], i] }.first(@top_k)
      peak = values[ids[0]]
      weights = ids.map { |i| Math.exp((values[i] - peak) / @temperature) }
      limit = @top_p * weights.sum
      sum = 0.0
      kept = weights.take_while { |w| w >= @min_p && sum < limit && (sum += w) }
      r = rng.rand * sum
      kept.each_with_index { |w, i| return ids[i] if (r -= w).negative? }
      ids[kept.size - 1]
    end
  end
end
