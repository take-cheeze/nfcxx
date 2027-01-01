# Kernel#require wrapped as zeitwerk wraps it
# allow-core-redef
module Kernel
  module_function

  alias_method :original_require, :require
  class << self
    alias_method :original_require, :require
  end

  def require(path)
    LOG << path
    original_require(path)
  end
end
LOG = []
require "json"
p LOG.first
begin
  require 5
rescue TypeError => e
  p e.class
end
