# The program's own Digest, or a Digest::SHA256 of its own in a module, wins over the runtime's.
module Digest
  class SHA256
    def self.hexdigest(v) = "own #{v}"
  end
end
module Tools
  module Digest
    class SHA256
      def self.hexdigest(v) = "tools #{v}"
    end
  end
  def self.go = Digest::SHA256.hexdigest(2)
end
[Digest::SHA256.hexdigest(1), Tools.go]
