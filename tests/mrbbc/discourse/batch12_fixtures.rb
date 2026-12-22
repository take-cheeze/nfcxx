# Fixtures for tests/bc2cpp/mrbbc_discourse_batch12.rb: what the pinned DiscourseConnectBase calls outside itself: ActiveSupport's
# durations, Rack::Utils' query codec, Base64, CGI.escape, an HMAC stand-in (the same digest on both sides), secure_compare and
# Hash#to_json.
class Integer
  def minutes = self * 60
  def hours = self * 3600
end

module Base64
  def self.strict_encode64(text) = [text].pack('m0')
  def self.decode64(text) = text.unpack1('m')
end

module CGI
  def self.escape(text)
    out = ''.dup
    text.each_byte do |byte|
      char = byte.chr
      if char =~ /[a-zA-Z0-9_.\-]/
        out << char
      elsif char == ' '
        out << '+'
      else
        out << '%' << byte.to_s(16).rjust(2, '0').upcase
      end
    end
    out
  end

  def self.unescape(text) = text.tr('+', ' ').gsub(/%([0-9a-fA-F]{2})/) { $1.to_i(16).chr }
end

module Rack
  module Utils
    def self.parse_query(query)
      result = {}
      query.to_s.split('&').each do |pair|
        key, value = pair.split('=', 2)
        result[CGI.unescape(key)] = value.nil? ? nil : CGI.unescape(value)
      end
      result
    end

    def self.build_query(params)
      params.to_a.map { |key, value| "#{CGI.escape(key.to_s)}=#{CGI.escape(value.to_s)}" }.join('&')
    end
  end
end

module OpenSSL
  module HMAC
    def self.hexdigest(algorithm, secret, payload)
      h = 5381
      "#{algorithm}|#{secret}|#{payload}".each_byte { |b| h = (h * 33 + b) % 4_294_967_296 }
      h.to_s(16).rjust(8, '0') * 8
    end
  end
end

module ActiveSupport
  module SecurityUtils
    def self.secure_compare(a, b) = a == b
  end
end

class Hash
  def to_json = "{#{to_a.map { |k, v| "#{k.to_s.inspect}:#{v.inspect}" }.join(',')}}"
end

# ---- what HasErrors, PostActionResult and RakeHelpers call outside themselves ----
class Object
  def blank? = false
end

class Array
  def exclude?(item) = !include?(item)
end

module ActiveModel
  class Errors
    def initialize(base)
      @base = base
      @list = []
    end

    def add(attribute, message, **options) = @list << [attribute, options.empty? ? message : "#{message} #{options.to_a}"]
    def [](attribute) = @list.select { |a, _| a == attribute }.map { |_, m| m }
    def full_messages = @list.map { |a, m| a == :base ? m.to_s : "#{a} #{m}" }
  end
end

module ActiveRecord
  class Rollback < StandardError; end
end

module Rails
  Env = Struct.new(:name) do
    def test? = name == 'test'
  end

  def self.env = @env ||= Env.new('production')
  def self.env=(name)
    @env = Env.new(name)
  end
end
