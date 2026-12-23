# The declarations through a literal send with a method name built at run time, where the methods are called only as self
# calls (their names are in no other call): each finds the def by its name.
class SdrP
  def sdr_run; :p; end
  def sdr_und; :p; end
  def sdr_ali; :p; end
  def sdr_pri; :p; end
  def sdr_pro; :p; end
  def sdr_pub; :p; end
end
class SdrK < SdrP
  def sdr_run; :k; end
  def sdr_und; :k; end
  def sdr_ali; :k; end
  def sdr_pri; :k; end
  def sdr_pro; :k; end
  private
  def sdr_pub; :k; end
  public
  def und; sdr_und(); rescue NoMethodError; :none; end
  def go; [sdr_run(), und, sdr_ali(), sdr_pri(), sdr_pro(), sdr_pub()]; end
end
pre = %w[sdr_].first
SdrK.send(:remove_method, pre + "run")
SdrK.send(:undef_method, pre + "und")
SdrK.__send__(:alias_method, pre + "ali", pre + "pub")
SdrK.send(:private, pre + "pri")
SdrK.send(:protected, pre + "pro")
SdrK.send(:public, pre + "pub")
o = SdrK.new
vis = [-> { o.sdr_pri }, -> { o.sdr_pro }, -> { o.sdr_pub }].map do |f|
  begin
    f.call
  rescue NoMethodError => e
    e.class
  end
end
[o.go, vis]
