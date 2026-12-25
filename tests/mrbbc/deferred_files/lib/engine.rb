# frozen_string_literal: true

# a comment
module ::Blog
  class Engine
    NAME = PLUGIN_NAME
    def self.at = [__FILE__.split("/").last, __LINE__]
  end
end
require_relative "helper"
return if Blog::Helper::STOP
raise "not here"
