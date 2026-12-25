module Parser
  class PlainParser < Base
    def run = [@code, KEYS.size]
  end
end
ORDER << :parser_default
