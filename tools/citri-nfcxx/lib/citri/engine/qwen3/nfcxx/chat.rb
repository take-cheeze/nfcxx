require 'json'
require 'securerandom'
require_relative 'tokenizer'

class Citri::Engine::Qwen3::NFCXX
  # Text turns and function calls in the form of Qwen3's chat template. The prompt is a list of [text, whether it is the template's]:
  # a message can so mention <|im_end|> without ending itself.
  class Chat
    ROLES = %w[system developer user assistant tool].freeze
    attr_reader :tools

    def initialize(messages, tools, choice)
      raise ArgumentError, 'messages must be a nonempty array' unless messages.is_a?(Array) && !messages.empty?
      raise ArgumentError, 'tool_choice must be auto or none' unless %w[auto none].include?(choice)
      raise ArgumentError, 'tools must be an array' unless tools.is_a?(Array)
      @tools = choice == 'none' ? [] : tools
      @tools.each do |t|
        f = t['function'] if t.is_a?(Hash) && t['type'] == 'function'
        raise ArgumentError, 'expected a function tool definition' unless f.is_a?(Hash) && f['name'].is_a?(String) && !f['name'].empty?
      end
      @messages = messages.map do |m|
        raise ArgumentError, 'invalid chat message' unless m.is_a?(Hash) && ROLES.include?(m['role'])
        {role: m['role'] == 'developer' ? 'system' : m['role'], text: text(m), calls: calls(m), reasoning: m['reasoning_content']}
      end
    end

    def parts(thinking)
      @parts = []
      system = @messages[0][:role] == 'system' ? @messages[0][:text] : nil
      if !@tools.empty?
        mark("<|im_start|>system\n")
        plain("#{system}\n\n") if system
        mark("# Tools\n\nYou may call one or more functions to assist with the user query.\n\n" \
             "You are provided with function signatures within <tools></tools> XML tags:\n<tools>")
        @tools.each { |t| plain("\n#{Chat.json(t)}") }
        mark("\n</tools>\n\nFor each function call, return a json object with function name and arguments within " \
             "<tool_call></tool_call> XML tags:\n<tool_call>\n{\"name\": <function-name>, \"arguments\": <args-json-object>}\n</tool_call><|im_end|>\n")
      elsif system
        mark("<|im_start|>system\n")
        plain(system)
        mark("<|im_end|>\n")
      end
      last_user = @messages.rindex { |m| m[:role] == 'user' && !m[:text].match?(%r{\A<tool_response>.*</tool_response>\z}m) } || @messages.size - 1
      @messages.each_with_index do |m, i|
        case m[:role]
        when 'user', 'system'
          next if i.zero? && m[:role] == 'system'
          mark("<|im_start|>#{m[:role]}\n")
          plain(m[:text])
          mark("<|im_end|>\n")
        when 'assistant' then assistant(m, i > last_user, i == @messages.size - 1)
        when 'tool'   # the results that follow each other are one turn
          mark('<|im_start|>user') unless i.positive? && @messages[i - 1][:role] == 'tool'
          mark("\n<tool_response>\n")
          plain(m[:text])
          mark("\n</tool_response>")
          mark("<|im_end|>\n") unless @messages[i + 1]&.fetch(:role) == 'tool'
        end
      end
      mark("<|im_start|>assistant\n")
      mark("<think>\n\n</think>\n\n") unless thinking
      @parts
    end

    def tokens(tokenizer, thinking) = tokenizer.encode_parts(parts(thinking))

    # {"name": ..., "arguments": {...}} between <tool_call> and </tool_call>, or nil
    def parse_call(text)
      call = JSON.parse(text)
      return unless call.is_a?(Hash) && call['arguments'].is_a?(Hash) && @tools.any? { |t| t.dig('function', 'name') == call['name'] }
      {id: "call_#{SecureRandom.hex(10)}", type: 'function', function: {name: call['name'], arguments: JSON.generate(call['arguments'])}}
    rescue JSON::ParserError
      nil
    end

    # JSON as Python's json.dumps writes it, which the model was trained on
    def self.json(v)
      case v
      when Hash then "{#{v.map { |k, x| "#{JSON.generate(k.to_s)}: #{json(x)}" }.join(', ')}}"
      when Array then "[#{v.map { |x| json(x) }.join(', ')}]"
      else JSON.generate(v)
      end
    end

    private

    def mark(s) = @parts << [s, true]
    def plain(s) = s.empty? || @parts << [s, false]

    def assistant(m, recent, last)
      content = m[:text]
      reasoning = m[:reasoning]
      unless reasoning.is_a?(String)
        reasoning = ''
        if content.include?('</think>')
          reasoning = content.split('</think>', -1).first.sub(/\n+\z/, '').split('<think>', -1).last.to_s.sub(/\A\n+/, '')
          content = content.split('</think>', -1).last.sub(/\A\n+/, '')
        end
      end
      mark("<|im_start|>assistant\n")
      if recent && (last || !reasoning.empty?)   # only the reasoning since the last question is kept
        mark("<think>\n")
        plain(reasoning.gsub(/\A\n+|\n+\z/, ''))
        mark("\n</think>\n\n")
        content = content.sub(/\A\n+/, '')
      end
      plain(content)
      m[:calls].each_with_index do |(name, arguments), i|
        mark("#{"\n" if i.positive? || !content.empty?}<tool_call>\n")
        plain("{\"name\": #{JSON.generate(name)}, \"arguments\": #{Chat.json(arguments)}}")
        mark("\n</tool_call>")
      end
      mark("<|im_end|>\n")
    end

    def text(m)
      c = m['content']
      if c.is_a?(Array)
        c = c.map do |p|
          raise ArgumentError, 'only text content is supported' unless p.is_a?(Hash) && p['type'] == 'text' && p['text'].is_a?(String)
          p['text']
        end.join
      end
      c = '' if c.nil? && m['role'] == 'assistant'
      raise ArgumentError, 'expected text message content' unless c.is_a?(String)
      c
    end

    def calls(m)
      list = m['tool_calls'] || []
      raise ArgumentError, 'tool_calls must be an array' unless list.is_a?(Array)
      list.map do |c|
        f = c['function'] if c.is_a?(Hash)
        raise ArgumentError, 'invalid assistant tool call' unless f.is_a?(Hash) && f['name'].is_a?(String)
        arguments = f['arguments'].is_a?(String) ? JSON.parse(f['arguments']) : f['arguments']
        raise ArgumentError, 'function arguments must be a JSON object' unless arguments.is_a?(Hash)
        [f['name'], arguments]
      rescue JSON::ParserError
        raise ArgumentError, 'function arguments must be a JSON object'
      end
    end
  end
end
