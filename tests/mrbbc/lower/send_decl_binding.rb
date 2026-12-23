# Each declaration that changes a method table, with a literal name and with a name built at run time, in a class body and
# through a literal send: the calls after it (an explicit receiver's and a self call) see the changed table.
pre = %w[sdb_].first
$sdb_pre = pre
class Sdb1P; def sdb_m1; :p; end; end
class Sdb1 < Sdb1P; def sdb_m1; :k; end; def go; sdb_m1(); end; end
class Sdb1; remove_method :sdb_m1; end
class Sdb2P; def sdb_m2; :p; end; end
class Sdb2 < Sdb2P; def sdb_m2; :k; end; def go; sdb_m2(); end; end
Sdb2.send(:remove_method, :sdb_m2)
class Sdb3P; def sdb_m3; :p; end; end
class Sdb3 < Sdb3P; def sdb_m3; :k; end; def go; sdb_m3(); end; end
class Sdb3; remove_method ($sdb_pre + "m3").to_sym; end
class Sdb4P; def sdb_m4; :p; end; end
class Sdb4 < Sdb4P; def sdb_m4; :k; end; def go; sdb_m4(); end; end
Sdb4.__send__(:remove_method, (pre + "m4"))
class Sdb5P; def sdb_m5; :p; end; end
class Sdb5 < Sdb5P; def sdb_m5; :k; end; def go; sdb_m5(); end; end
class Sdb5; undef_method :sdb_m5; end
class Sdb6P; def sdb_m6; :p; end; end
class Sdb6 < Sdb6P; def sdb_m6; :k; end; def go; sdb_m6(); end; end
Sdb6.send(:undef_method, :sdb_m6)
class Sdb7P; def sdb_m7; :p; end; end
class Sdb7 < Sdb7P; def sdb_m7; :k; end; def go; sdb_m7(); end; end
class Sdb7; undef_method ($sdb_pre + "m7").to_sym; end
class Sdb8P; def sdb_m8; :p; end; end
class Sdb8 < Sdb8P; def sdb_m8; :k; end; def go; sdb_m8(); end; end
Sdb8.send(:undef_method, (pre + "m8"))
class Sdb9P; def sdb_m9; :p; end; end
class Sdb9 < Sdb9P; def sdb_m9; :k; end; def go; sdb_m9(); end; end
class Sdb9; alias_method :sdb_m9_also, :sdb_m9; end
class Sdb10P; def sdb_m10; :p; end; end
class Sdb10 < Sdb10P; def sdb_m10; :k; end; def go; sdb_m10(); end; end
Sdb10.__send__(:alias_method, :sdb_m10_also, :sdb_m10)
class Sdb11P; def sdb_m11; :p; end; end
class Sdb11 < Sdb11P; def sdb_m11; :k; end; def go; sdb_m11(); end; end
class Sdb11; alias_method :sdb_m11_also, ($sdb_pre + "m11").to_sym; end
class Sdb12P; def sdb_m12; :p; end; end
class Sdb12 < Sdb12P; def sdb_m12; :k; end; def go; sdb_m12(); end; end
Sdb12.send(:alias_method, :sdb_m12_also, (pre + "m12"))
class Sdb13P; def sdb_m13; :p; end; end
class Sdb13 < Sdb13P; def sdb_m13; :k; end; def go; sdb_m13(); end; end
class Sdb13; private :sdb_m13; end
class Sdb14P; def sdb_m14; :p; end; end
class Sdb14 < Sdb14P; def sdb_m14; :k; end; def go; sdb_m14(); end; end
Sdb14.send(:private, :sdb_m14)
class Sdb15P; def sdb_m15; :p; end; end
class Sdb15 < Sdb15P; def sdb_m15; :k; end; def go; sdb_m15(); end; end
class Sdb15; private ($sdb_pre + "m15").to_sym; end
class Sdb16P; def sdb_m16; :p; end; end
class Sdb16 < Sdb16P; def sdb_m16; :k; end; def go; sdb_m16(); end; end
Sdb16.__send__(:private, (pre + "m16"))
class Sdb17P; def sdb_m17; :p; end; end
class Sdb17 < Sdb17P; def sdb_m17; :k; end; def go; sdb_m17(); end; end
class Sdb17; protected :sdb_m17; end
class Sdb18P; def sdb_m18; :p; end; end
class Sdb18 < Sdb18P; def sdb_m18; :k; end; def go; sdb_m18(); end; end
Sdb18.send(:protected, :sdb_m18)
class Sdb19P; def sdb_m19; :p; end; end
class Sdb19 < Sdb19P; def sdb_m19; :k; end; def go; sdb_m19(); end; end
class Sdb19; protected ($sdb_pre + "m19").to_sym; end
class Sdb20P; def sdb_m20; :p; end; end
class Sdb20 < Sdb20P; def sdb_m20; :k; end; def go; sdb_m20(); end; end
Sdb20.send(:protected, (pre + "m20"))
class Sdb21; private; def sdb_m21; :k; end; end
class Sdb21; public :sdb_m21; end
class Sdb22; private; def sdb_m22; :k; end; end
Sdb22.__send__(:public, :sdb_m22)
class Sdb23; private; def sdb_m23; :k; end; end
class Sdb23; public ($sdb_pre + "m23").to_sym; end
class Sdb24; private; def sdb_m24; :k; end; end
Sdb24.send(:public, (pre + "m24"))
class Sdb25P; def sdb_m25; :p; end; end
class Sdb25 < Sdb25P; def sdb_m25; :k; end; def go; sdb_m25(); end; end
class Sdb25; define_method(:sdb_m25) { :d }; end
class Sdb26P; def sdb_m26; :p; end; end
class Sdb26 < Sdb26P; def sdb_m26; :k; end; def go; sdb_m26(); end; end
Sdb26.send(:define_method, :sdb_m26) { :d }
class Sdb27P; def sdb_m27; :p; end; end
class Sdb27 < Sdb27P; def sdb_m27; :k; end; def go; sdb_m27(); end; end
class Sdb27; define_method(($sdb_pre + "m27").to_sym) { :d }; end
class Sdb28P; def sdb_m28; :p; end; end
class Sdb28 < Sdb28P; def sdb_m28; :k; end; def go; sdb_m28(); end; end
Sdb28.__send__(:define_method, (pre + "m28")) { :d }
module Sdb29; def sdb_m29; :f; end; end
module Sdb29; module_function :sdb_m29; end
module Sdb30; def sdb_m30; :f; end; end
module Sdb30; module_function ($sdb_pre + "m30").to_sym; end
class Sdb31; def self.sdb_m31; :c; end; def self.go; sdb_m31(); end; end
class Sdb31; private_class_method :sdb_m31; end
class Sdb32; def self.sdb_m32; :c; end; def self.go; sdb_m32(); end; end
class Sdb32; private_class_method ($sdb_pre + "m32"); end
r = [Sdb1.new.sdb_m1, Sdb2.new.sdb_m2,
     Sdb3.new.sdb_m3, Sdb4.new.sdb_m4,
     (begin; Sdb5.new.sdb_m5; rescue NoMethodError; :none; end), (begin; Sdb6.new.sdb_m6; rescue NoMethodError; :none; end),
     (begin; Sdb7.new.sdb_m7; rescue NoMethodError; :none; end), (begin; Sdb8.new.sdb_m8; rescue NoMethodError; :none; end),
     Sdb9.new.sdb_m9_also, Sdb10.new.sdb_m10_also,
     Sdb11.new.sdb_m11_also, Sdb12.new.sdb_m12_also,
     [(begin; Sdb13.new.sdb_m13; rescue NoMethodError; :none; end), Sdb13.new.go], [(begin; Sdb14.new.sdb_m14; rescue NoMethodError; :none; end), Sdb14.new.go],
     [(begin; Sdb15.new.sdb_m15; rescue NoMethodError; :none; end), Sdb15.new.go], [(begin; Sdb16.new.sdb_m16; rescue NoMethodError; :none; end), Sdb16.new.go],
     [(begin; Sdb17.new.sdb_m17; rescue NoMethodError; :none; end), Sdb17.new.go], [(begin; Sdb18.new.sdb_m18; rescue NoMethodError; :none; end), Sdb18.new.go],
     [(begin; Sdb19.new.sdb_m19; rescue NoMethodError; :none; end), Sdb19.new.go], [(begin; Sdb20.new.sdb_m20; rescue NoMethodError; :none; end), Sdb20.new.go],
     Sdb21.new.sdb_m21, Sdb22.new.sdb_m22,
     Sdb23.new.sdb_m23, Sdb24.new.sdb_m24,
     [Sdb25.new.sdb_m25, Sdb25.new.go], [Sdb26.new.sdb_m26, Sdb26.new.go],
     [Sdb27.new.sdb_m27, Sdb27.new.go], [Sdb28.new.sdb_m28, Sdb28.new.go],
     Sdb29.sdb_m29, Sdb30.sdb_m30,
     [(begin; Sdb31.sdb_m31; rescue NoMethodError; :none; end), Sdb31.go], [(begin; Sdb32.sdb_m32; rescue NoMethodError; :none; end), Sdb32.go]]
r
