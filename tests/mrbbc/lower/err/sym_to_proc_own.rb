class Symbol
  def to_proc = Proc.new { |x| [self, x] }
end
[1, 2].map(&:odd?)
