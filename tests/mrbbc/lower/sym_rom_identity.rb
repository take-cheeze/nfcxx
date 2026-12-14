# The program's names are ROM symbols under --sym-ids (sym_rom_identity.flags): a symbol reached by a name made at run
# time is the same symbol, and a name the program never wrote is a new one.
class Box
  attr_reader :width
  def initialize; @width = 3; end
end
made = ["wid", "th"].join.to_sym
puts((made.equal?(:width)).inspect)
puts((made == :width).inspect)
puts((made.object_id == :width.object_id).inspect)
puts((Box.new.respond_to?(("wid" + "th").to_sym)).inspect)
fresh = ("zz_not_" + "in_program").to_sym
puts((fresh).inspect)
puts((fresh == :width).inspect)
puts((fresh == ("zz_not_in" + "_program").to_sym).inspect)
puts((%w[width height depth].map(&:to_sym)).inspect)
puts(([:width, :height].include?("height".to_sym)).inspect)
h = {width: 1}
puts((h["width".to_sym]).inspect)
puts((:width <=> :height).inspect)
puts((:height.size).inspect)
