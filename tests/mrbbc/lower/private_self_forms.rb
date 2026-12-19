# A private method is callable with an explicit `self` receiver, whatever the arguments compute (CRuby's run: the
# pinned mruby 4.0 refuses the attribute writers). Another receiver is still a NoMethodError.
class A
  def initialize; @i=0; @a=nil; @h={}; end
  def t(n)
    r=[]
    begin; self.index = 4; r<<@i; rescue NoMethodError=>e; r<<:e1; end
    begin; self.index = n; r<<@i; rescue NoMethodError=>e; r<<:e2; end
    begin; self.index = [n,2].max; r<<@i; rescue NoMethodError=>e; r<<:e3; end
    begin; self.index = n > 1 ? n : 0; r<<@i; rescue NoMethodError=>e; r<<:e4; end
    begin; self.index += 1; r<<@i; rescue NoMethodError=>e; r<<:e5; end
    begin; self.a ||= 7; r<<@a; rescue NoMethodError=>e; r<<:e6; end
    begin; self.a &&= n*2; r<<@a; rescue NoMethodError=>e; r<<:e7; end
    begin; self[1] = 2; r<<@h; rescue NoMethodError=>e; r<<:e8; end
    begin; self[1] += 3; r<<@h; rescue NoMethodError=>e; r<<:e9; end
    begin; self[n] ||= n+1; r<<@h; rescue NoMethodError=>e; r<<:e10; end
    begin; self.index, self.a = 8, 9; r<<[@i,@a]; rescue NoMethodError=>e; r<<:e11; end
    begin; r<<self[1]; rescue NoMethodError=>e; r<<:e12; end
    begin; r<<self.priv; rescue NoMethodError=>e; r<<:e13; end
    begin; r<<self.priv1(n+1); rescue NoMethodError=>e; r<<:e14; end
    begin; r<<(self.index = n*3); rescue NoMethodError=>e; r<<:e15; end
    begin; r<<(self + 1); rescue NoMethodError=>e; r<<:e16; end
    begin; r<<(self == n); rescue NoMethodError=>e; r<<:e17; end
    begin; r<<-self; rescue NoMethodError=>e; r<<:e18; end
    begin; o=self; o.index = 1; r<<:ok19; rescue NoMethodError=>e; r<<:e19; end
    begin; A.new.index = n + 1; r<<:ok23; rescue NoMethodError=>e; r<<:e23; end
    begin; o=self; o.index = [n].max; r<<:ok24; rescue NoMethodError=>e; r<<:e24; end
    begin; [1].each { self.index = n+5 }; r<<@i; rescue NoMethodError=>e; r<<:e22; end
    r
  end
  private
  def index=(v); @i=v; 99; end
  def index; @i; end
  def a=(v); @a=v; end
  def a; @a; end
  def [](k); @h[k]; end
  def []=(k,v); @h[k]=v; end
  def priv; 1; end
  def priv1(x); x; end
  def +(o); o; end
  def ==(o); true; end
  def -@; :neg; end
end
A.new.t(5)
