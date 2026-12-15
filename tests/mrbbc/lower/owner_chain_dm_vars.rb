class DmEach
  [:alpha, :beta].each do |m|
    define_method(m) { m.to_s }
  end
end

class DmConstEach
  NAMES = %w[one two]
  NAMES.each do |m|
    define_method("get_#{m}") { m }
  end
end

class DmHelper
  def self.def_helper(name)
    define_method("h_#{name}") { name.to_s }
  end
  def_helper(:x)
  def_helper(:y)
end

class OtherDefs
  def new; :other_new; end
  def hash; 123; end
  def dup; :other_dup; end
  def nil?; true; end
  def object_id; 456; end
  def equal?(o); false; end
  def eql?(o); false; end
  def respond_to?(m, inc = false); false; end
  def format(*a); "other_fmt"; end
  def sprintf(*a); "other_sprintf"; end
  def __send__(*a); :other_send; end
end

class Clean
  def initialize(v)
    @v = v
  end
  def val
    @v
  end
  def check
    [
      self.class.new(42).val,
      hash.is_a?(Integer),
      dup.val,
      nil?,
      object_id.is_a?(Integer),
      equal?(self),
      eql?(self),
      respond_to?(:val),
      respond_to?(:val, true),
      format("%d", @v),
      sprintf("%s", "ok"),
      __send__(:val)
    ]
  end
end

[DmEach.new.alpha, DmEach.new.beta, DmConstEach.new.get_one, DmConstEach.new.get_two, DmHelper.new.h_x, DmHelper.new.h_y, Clean.new(7).check]
