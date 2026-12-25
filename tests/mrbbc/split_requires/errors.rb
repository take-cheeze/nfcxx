# frozen_string_literal: true

class BaseError < StandardError
  def initialize(message = "base")
    super
  end
end
ORDER << :errors_first
require_relative 'errors_more'
ORDER << :errors_last
