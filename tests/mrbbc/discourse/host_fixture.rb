# Addressable boundary for the pinned URL methods (normalize_host and parse_uri). Parsing is a small deterministic model:
# a space or the word invalid raises Addressable::URI::InvalidURIError; otherwise the text is split into scheme, host, path
# and query. This is a fixture, not Addressable: it tests the methods' own rescue, guard and string logic.
module Addressable
  class URI
    class InvalidURIError < StandardError
    end

    def self.parse(text)
      raise Addressable::URI::InvalidURIError, "invalid" if text.include?(" ") || text == "invalid"
      FixtureAddressURI.new(text)
    end
  end
end

class FixtureAddressURI
  def initialize(text)
    @text = text
  end

  def host
    rest = @text.include?("://") ? @text.split("://", 2)[1] : @text
    rest.split("/", 2)[0].split("?", 2)[0]
  end

  def normalized_host
    host.downcase
  end

  def scheme
    @text.include?("://") ? @text.split("://", 2)[0] : nil
  end

  def path
    rest = @text.include?("://") ? @text.split("://", 2)[1] : @text
    rest.include?("/") ? "/" + rest.split("/", 2)[1].split("?", 2)[0] : ""
  end

  def query
    @text.include?("?") ? @text.split("?", 2)[1] : nil
  end
end
