require 'json'
require_relative 'base'

class Citri::Engine::Qwen3::NFCXX
  # The byte-level BPE of Qwen's tokenizer.json.
  class Tokenizer
    # GPT-2's names of the bytes: the printable ones are themselves, the others follow 255.
    BYTES = begin
      same = [*33..126, *161..172, *174..255]
      other = (0..255).to_a - same
      (same.map { |b| [b, b] } + other.each_with_index.map { |b, i| [b, 256 + i] }).sort.map { |_, c| [c].pack('U') }.freeze
    end
    VALUES = BYTES.each_with_index.to_h.freeze
    CACHE = 50_000

    attr_reader :special

    def initialize(path)
      data = JSON.parse(File.read(path, encoding: 'UTF-8'))
      model = data.fetch('model')
      raise ArgumentError, "#{path}: expected a BPE tokenizer" unless model['type'] == 'BPE' && !model['byte_fallback']
      @ids = model.fetch('vocab')
      @ranks = model.fetch('merges').each_with_index.to_h { |m, i| [m.is_a?(Array) ? m : m.split(' ', 2), i] }
      @pieces = @ids.to_h { |s, id| [id, s.each_char.map { |c| VALUES[c] || raise(ArgumentError, "#{path}: not byte-level") }.pack('C*')] }
      @added = data.fetch('added_tokens', []).to_h { |t| [t.fetch('content'), t.fetch('id')] }
      @special = data.fetch('added_tokens', []).select { |t| t['special'] }.map { |t| t['id'] }
      @added.each { |s, id| @pieces[id] = s.b }
      # Of two that start at one place, the longer
      @added_pattern = Regexp.union(@added.keys.sort_by { |s| -s.size }) unless @added.empty?
      @nfc = JSON.generate(data['normalizer']).include?('"NFC"')
      steps = data['pre_tokenizer'] ? data['pre_tokenizer']['pretokenizers'] || [data['pre_tokenizer']] : []
      split = steps.find { |s| s['type'] == 'Split' }
      raise ArgumentError, "#{path}: expected a Split and a ByteLevel pre-tokenizer" unless split && steps.any? { |s| s['type'] == 'ByteLevel' }
      # The pattern is Oniguruma's, and so is Ruby's engine; \s there is Unicode's white space, Ruby's is ASCII's
      @split = Regexp.new(split.dig('pattern', 'Regex').gsub('[^\s', '[^[:space:]').gsub('\s', '[[:space:]]').gsub('\S', '[^[:space:]]'))
      @cache = {}
    end

    def id(text) = @added[text] || @ids[text]
    def piece(id) = @pieces.fetch(id, ''.b)

    def encode(text) = encode_parts([[text, true]])

    # The tokens of the texts one after another. The text of an added token, such as <|im_end|>, is that token only in a part whose
    # flag says so: in a message it is ordinary text. What is between the added tokens is split as one text, whatever parts it is from.
    def encode_parts(parts)
      pieces = [+'']
      parts.each do |text, added|
        text = text.dup.force_encoding(Encoding::UTF_8)
        text = text.scrub unless text.valid_encoding?
        position = 0
        while added && @added_pattern && (m = @added_pattern.match(text, position))
          pieces.last << text[position...m.begin(0)]
          pieces << @added.fetch(m[0]) << +''
          position = m.end(0)
        end
        pieces.last << text[position..]
      end
      pieces.flat_map { |p| p.is_a?(Integer) ? [p] : ordinary(p) }
    end

    def decode(ids) = ids.map { |i| piece(i) }.join.force_encoding(Encoding::UTF_8)

    private

    def ordinary(text)
      return [] if text.empty?
      text = text.unicode_normalize(:nfc) if @nfc
      ids = []
      text.scan(@split) { ids.concat(word($&)) }
      ids
    end

    def word(text)
      @cache.clear if @cache.size > CACHE
      @cache[text] ||= merge(text.each_byte.map { |b| BYTES[b] }).map { |s| @ids.fetch(s) }
    end

    # Merges the pair of the lowest rank, everywhere, until none is left
    def merge(parts)
      while parts.size > 1
        rank, pair = parts.each_cons(2).filter_map { |p| (r = @ranks[p]) && [r, p] }.min_by(&:first)
        break unless rank
        out = []
        i = 0
        while i < parts.size
          if parts[i] == pair[0] && parts[i + 1] == pair[1]
            out << parts[i] + parts[i + 1]
            i += 2
          else
            out << parts[i]
            i += 1
          end
        end
        parts = out
      end
      parts
    end
  end
end
