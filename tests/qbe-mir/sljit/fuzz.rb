# Random QBE IL for the sljit tier's register allocation (tests/qbe-mir/sljit.sh runs it by sljit and by MIR):
#   ruby fuzz.rb SEED > OUT.ssa      a program of four functions that prints what each returns
# Nested ifs and loops with phis (values that swap and rotate, used after their loop too), temporaries assigned many
# times, integer and floating point values, calls with up to eight arguments, loads and stores; a quarter of the
# functions have their blocks shuffled.
class G
  def initialize(seed); @r=Random.new(seed); @n=0; @shuf=@r.rand(4)==0; end
  def t; "%t#{@n+=1}"; end
  def l; "@b#{@n+=1}"; end
  def pick(a)=a[@r.rand(a.size)]
  def emit(s)=@cur[1] << "\t#{s}"
  def start(n)=(@blocks << (@cur=[n,[]]))
  def val(c) = @r.rand(6)==0 ? {l: @r.rand(-9..99).to_s, w: @r.rand(-9..99).to_s, d: "d_#{@r.rand(9)}.5", s: "s_#{@r.rand(9)}.25"}[c] : pick(@env[c]+@vars[c]) || "0"
  def tmpval(c)=pick(@env[c]+@vars[c])
  def op
    c=pick(%i[l l l w w d d s]); d=@r.rand(5)==0 ? pick(@vars[c]) : t
    if %i[l w].include? c
      case @r.rand(17)
      when 0..7 then emit "#{d} =#{c} #{pick(%w[add sub mul xor and or])} #{val c}, #{val c}"
      when 8 then emit "#{d} =#{c} #{pick(%w[shl shr sar])} #{val c}, #{@r.rand(2)==0 ? @r.rand(31) : (q=t; emit("#{q} =w and #{val :w}, 31"); q)}"
      when 9 then q=t; emit "#{q} =#{c} or #{val c}, 1"; q2=t; emit "#{q2} =#{c} and #{q}, 255"; emit "#{d} =#{c} #{pick(%w[div rem udiv urem])} #{val c}, #{q2}"
      when 10 then emit "#{d} =#{c} c#{pick(%w[eq ne slt sle ult uge sgt])}#{k=pick(%i[l w])} #{val k}, #{val k}"
      when 11 then c==:l ? emit("#{d} =l ext#{pick(%w[sw uw sh ub])} #{val :w}") : emit("#{d} =w ext#{pick(%w[sb uh])} #{val :w}")
      when 12 then emit "#{d} =#{c} c#{pick(%w[lt gt eq ne le])}#{k=pick(%i[d s])} #{val k}, #{val k}"
      when 13 then a=addr; emit "#{d} =#{c} load#{pick(c==:l ? %w[l sw ub sh] : %w[w ub sh])} #{a}"
      when 14 then a=addr; emit "store#{c} #{val c}, #{a}"; return
      when 15 then n=@r.rand(1..8); emit "#{d} =#{c} call $f#{n}(#{(1..n).map{|i| "#{k=%i[l w d s][i%4]} #{val k}"}.join(', ')})".then{|s| c==:w ? s : s}
      else emit "#{d} =#{c} copy #{val c}" end
    else
      case @r.rand(10)
      when 0..4 then emit "#{d} =#{c} #{pick(%w[add sub mul])} #{val c}, #{val c}"
      when 5 then emit "#{d} =#{c} #{pick(%w[swtof sltof])} #{x=val(:w)}".sub(/sltof .*/){"sltof #{val :l}"}
      when 6 then a=addr; emit "#{d} =#{c} load#{c} #{a}"
      when 7 then a=addr; emit "store#{c} #{val c}, #{a}"; return
      when 8 then c==:d ? emit("#{d} =d exts #{val :s}") : emit("#{d} =s truncd #{val :d}")
      else emit "#{d} =#{c} call $g#{c}(d #{val :d}, l #{val :l})" end
    end
    @env[c] << d unless @vars[c].include? d
  end
  def addr; q=t; emit "#{q} =l and #{val :l}, 120"; q2=t; emit "#{q2} =l add %mem, #{q}"; q2; end
  def snap = @env.transform_values(&:dup)
  def body(dep)
    @r.rand(1..6).times do
      x=@r.rand(10)
      if x<6||dep>3 then @r.rand(1..5).times{op}
      elsif x<8 then iff dep
      else loop_ dep end
    end
  end
  def iff(dep)
    c=t; emit "#{c} =w c#{pick(%w[slt ne sgt])}w #{val :w}, #{val :w}"; a,b,j=l,l,l; emit "jnz #{c}, #{a}, #{b}"
    s=snap; start a; body dep+1; ea=@cur[0]; va=%i[l w d s].map{|k| [k,val(k)]}; emit "jmp #{j}"
    @env=s.transform_values(&:dup); start b; body dep+1; eb=@cur[0]; vb=%i[l w d s].map{|k| [k,val(k)]}; emit "jmp #{j}"
    @env=s; start j
    va.zip(vb){|(k,x),(_,y)| d=t; emit "#{d} =#{k} phi #{ea} #{x}, #{eb} #{y}"; @env[k] << d}
  end
  def loop_(dep)
    h,e=l,l; i=t; i1=t; pre=@cur[0]
    ph=(1..@r.rand(1..5)).map{k=pick(%i[l w d s]); [k,t,val(k)]}
    @blocks.last[1] << "\tjmp #{h}"; start h; at=@cur; s=snap; ph.each{|k,d,_| @env[k]<<d}; @env[:w]<<i
    body dep+1; emit "#{i1} =w add #{i}, 1"; c=t; emit "#{c} =w csltw #{i1}, #{@r.rand(2..5)}"
    last=@cur[0]; nx=ph.map{|k,d,_| o=ph.select{|q| q[0]==k}; @r.rand(2)==0 ? pick(o)[1] : val(k)}
    at[1].unshift("\t#{i} =w phi #{pre} 0, #{last} #{i1}", *ph.each_with_index.map{|(k,d,v),n| "\t#{d} =#{k} phi #{pre} #{v}, #{last} #{nx[n]}"})
    emit "jnz #{c}, #{h}, #{e}"; start e   # (values of the loop stay usable after it)
  end
  def func(name)
    @blocks=[]; @vars=%i[l w d s].to_h{|k| [k,(0..1).map{|i| "%v#{k}#{i}"}]}; @env=%i[l w d s].to_h{|k| [k,[]]}
    np=@r.rand(0..6); ps=(0...np).map{|i| k=pick(%i[l w l w d s]); @env[k]<<"%p#{i}"; "#{k} %p#{i}"}
    start "@start"; emit "%mem =l alloc8 128"; 16.times{|i| q=t; emit "#{q} =l add %mem, #{8*i}"; emit "storel #{i*4099}, #{q}"}
    @vars.each{|k,v| v.each_with_index{|x,i| emit "#{x} =#{k} copy #{k==:d ? "d_#{i}.5" : k==:s ? "s_#{i}.5" : i*77+3}"}}
    body 0
    emit "%h =l copy 1"; (@vars[:l]+@env[:l]).each{|x| emit "%h =l mul %h, 31"; emit "%h =l xor %h, #{x}"}
    (@vars[:w]+@env[:w]).each{|x| q=t; emit "#{q} =l extsw #{x}"; emit "%h =l mul %h, 37"; emit "%h =l add %h, #{q}"}
    [[:d,"d"],[:s,"s"]].each{|k,_| (@vars[k]+@env[k]).each{|x| q=t; emit "#{q} =l call $h#{k}(#{k} #{x})"; emit "%h =l add %h, #{q}"}}
    emit "ret %h"
    bs=@blocks; if @shuf && bs.size>3 then bs=[bs[0]]+bs[1..].shuffle(random:@r) end
    # (a block never falls through here: each ends with a jump)
    ["export function l $#{name}(#{ps.join(', ')}) {"]+bs.flat_map{|n,c| [n]+c}+["}"]
  end
  attr_reader :blocks
end
HELP=<<~'I'
  function l $hd(d %x) {
  @start
  	%b =w cod %x, %x
  	jnz %b, @a, @n
  @a
  	%l =l cast %x
  	ret %l
  @n
  	ret 7
  }
  function l $hs(s %x) {
  @start
  	%b =w cos %x, %x
  	jnz %b, @a, @n
  @a
  	%w =w cast %x
  	%l =l extuw %w
  	ret %l
  @n
  	ret 9
  }
  function d $gd(d %x, l %y) {
  @start
  	%z =d sltof %y
  	%q =d mul %x, d_0.5
  	%r =d add %z, %q
  	ret %r
  }
  function s $gs(d %x, l %y) {
  @start
  	%z =s sltof %y
  	%q =s truncd %x
  	%r =s sub %z, %q
  	ret %r
  }
I
seed=ARGV[0].to_i
out=[HELP]
(1..8).each{|n| ps=(1..n).map{|i| "#{%i[l w d s][i%4]} %a#{i}"}; b=["@start","\t%r =l copy #{n}"]
 (1..n).each{|i| k=%i[l w d s][i%4]; q={l: "\t%x =l copy %a#{i}", w: "\t%x =l extsw %a#{i}", d: "\t%x =l call $hd(d %a#{i})", s: "\t%x =l call $hs(s %a#{i})"}[k]; b << q << "\t%r =l mul %r, 33" << "\t%r =l add %r, %x"}
 out << "function l $f#{n}(#{ps.join(', ')}) {\n#{b.join("\n")}\n\tret %r\n}"}
m=["data $fmt = { b \"%lx\\n\", b 0 }","export function w $main() {","@start"]
4.times{|k| g=G.new(seed*100+k); f=g.func("t#{k}"); out << f.join("\n")
 args=f[0][/\((.*)\)/,1].split(', ').map.with_index{|a,i| c=a[0]; "#{c} #{ {'d'=>"d_#{i}.75",'s'=>"s_#{i}.5"}[c]||(i*1237-900)}"}
 m << "\t%r#{k} =l call $t#{k}(#{args.join(', ')})" << "\tcall $printf(l $fmt, ..., l %r#{k})"}
puts out, m, "\tret 0", "}"
