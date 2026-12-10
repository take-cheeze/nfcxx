# Fixtures for tests/bc2cpp/mrbbc_discourse_json_api_kit_more.rb: what the pinned JsonApiKit errors, request pieces,
# anchoring, page limits, removed filters and sorts, readable rules and URLs call outside themselves. Request stands in for
# lib/json_api_kit/request.rb (its LIST separator), MediaType for media_type.rb, Readable's PerRecord and PerUser for
# declarations/readable/*.rb, and Url for url.rb (an address and its parameters, without Rack's nested query).
class String
  def dasherize = tr('_', '-')
end

module JsonApiKit
  class Request
    LIST = ','
  end

  module MediaType
    JSON_API = 'application/vnd.api+json'
  end

  module Declarations
    class Readable
      class PerRecord
        def initialize(rule) = @rule = rule
        def kind = :per_record
      end

      class PerUser
        def initialize(rule) = @rule = rule
        def kind = :per_user
      end
    end
  end

  class Url
    def initialize(address, parameters = {})
      @address = address
      @parameters = parameters
    end

    def to_s = @parameters.empty? ? @address : "#{@address}?#{@parameters.map { |k, v| "#{k}=#{v}" }.join('&')}"
  end
end

Record = Struct.new(:namespace, :type, :id)
Removal = Struct.new(:type, :name)
