# Self calls of Kernel's require and raise in a `class << self` body (securerandom.rb's begin/rescue of `require 'openssl'`):
# the body's self is the singleton class; require is the closed world's no-op and raise is Kernel#raise.
module Lib
  class << self
    log = []
    begin
      raise RuntimeError, "no urandom"
      log << :urandom
    rescue RuntimeError
      begin
        require 'openssl'; log << :loaded
      rescue NoMethodError
        raise NotImplementedError, "No random device"
      end
    end
    begin
      raise ArgumentError, "in the body"
    rescue ArgumentError => e
      log << e.message
    end
    require 'zlib'
    LOGGED = log
    def log_of = LOGGED
  end
end
Lib.log_of
