# frozen_string_literal: true

module Parser
  KEYS = [:a, :b].freeze

  class Base
    def initialize(code)
      @code = code
    end
  end

  begin
    require 'definitely_not_installed_feature_x'
  rescue LoadError
    require_relative 'parser_default'
    Default = PlainParser
  end

  ORDER << :parser_last
  AFTER = "after"
  def self.fail_late
    raise "late"
  end
end
