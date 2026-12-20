# A bare format (or sprintf) with no definition in the program is Kernel's: ArgumentError, too few arguments
class K
  def go
    [(format rescue $!.class), (sprintf rescue $!.message), format("%d", 3)]
  end
end
[(begin; format; rescue ArgumentError => e; e.message; end), (begin; sprintf; rescue ArgumentError => e; e.message; end),
 K.new.go]
