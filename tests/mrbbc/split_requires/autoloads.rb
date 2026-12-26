# frozen_string_literal: true

# A constant that autoloads its file in the middle of a module body
module Autoloads
  FLAG = "flag"
  autoload :Late, File.join(__dir__, "autoloads_late.rb")

  def self.tracker=(value)
    @tracker = [value, Late::SEEN]
  end

  def self.tracker = @tracker

  self.tracker = :first
  LAST = Late::SEEN.size
end
