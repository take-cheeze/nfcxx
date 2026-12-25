# A case-insensitive Hash as Rack's HeaderHash: self.[] of its own, initialize_copy with super, each with super
# frozen_string_literal: true
    class HeaderHash < Hash # :nodoc:
      def self.[](headers)
        if headers.is_a?(HeaderHash) && !headers.frozen?
          return headers
        else
          return self.new(headers)
        end
      end

      def initialize(hash = {})
        super()
        @names = {}
        hash.each { |k, v| self[k] = v }
      end

      # on dup/clone, we need to duplicate @names hash
      def initialize_copy(other)
        super
        @names = other.names.dup
      end

      # on clear, we need to clear @names hash
      def clear
        super
        @names.clear
      end

      def each
        super do |k, v|
          yield(k, v.respond_to?(:to_ary) ? v.to_ary.join("\n") : v)
        end
      end

      def to_hash
        hash = {}
        each { |k, v| hash[k] = v }
        hash
      end

      def [](k)
        super(k) || super(@names[k.downcase])
      end

      def []=(k, v)
        canonical = k.downcase.freeze
        delete k if @names[canonical] && @names[canonical] != k # .delete is expensive, don't invoke it unless necessary
        @names[canonical] = k
        super k, v
      end

      def delete(k)
        canonical = k.downcase
        result = super @names.delete(canonical)
        result
      end

      def include?(k)
        super || @names.include?(k.downcase)
      end

      alias_method :has_key?, :include?
      alias_method :member?, :include?
      alias_method :key?, :include?

      def merge!(other)
        other.each { |k, v| self[k] = v }
        self
      end

      def merge(other)
        hash = dup
        hash.merge! other
      end

      def replace(other)
        clear
        other.each { |k, v| self[k] = v }
        self
      end

      protected
        def names
          @names
        end
    end
h = HeaderHash["A-b" => "1", "C" => ["x", "y"]]
p h["a-B"], h["A-b"], h["zz"], h.class
d = h.dup
p d["a-b"], d.to_hash
c = h.clone
p c["a-b"]
p h.merge("D" => 1)["d"], h.merge({ "e" => 2 }).class
p h.key?("c"), h.delete("a-b"), h.to_a
s = h.select { |k, v| k }
p s.class
r = h.reject { |k, v| k == "C" }
p r.class
f = HeaderHash[h.dup.freeze]
p f["c"]
class Resp
  def initialize(h) = @headers = HeaderHash[h]
  def go
    _, headers, _ = response = [200, @headers, []]
    p headers["x-y"], headers["C"]
    response
  end
end
Resp.new({ "C" => "1" }).go
Resp.new({}).go
