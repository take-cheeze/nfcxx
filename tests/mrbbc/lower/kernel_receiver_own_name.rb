# Kernel.raise and Kernel.format are Kernel's, also in a class that defines raise and format; a self call is the class's own
class OwnNames
  def raise(*args) = [:own, args.size]
  def format(*args) = [:own_format, args.size]

  def run
    caught = begin
      Kernel.raise(ArgumentError, "k")
    rescue ArgumentError => e
      e.message
    end
    [raise("x"), format("%d", 1), Kernel.format("%03d", 7), ::Kernel.format("%x", 255), caught]
  end
end
OwnNames.new.run
