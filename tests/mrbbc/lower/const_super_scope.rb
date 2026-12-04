# An unqualified constant after the lexical scopes is the superclasses' (optcarrot's mappers: `MAPPER_DB[4] = self` in
# `class MMC3 < ROM`), and two classes of one plain name in different scopes are two classes (CPU::OptimizedCodeBuilder,
# PPU::OptimizedCodeBuilder)
module Emu
  class Rom
    DB = { 0 => :nrom }
    LIMIT = 3
  end

  class Mmc < Rom
    DB[4] = :mmc
    def limits = [LIMIT, DB.size]
  end

  class Cpu
    class Builder
      OPTIONS = [:a]
    end
  end

  class Ppu
    class Builder
      OPTIONS = [:b, :c]
    end
  end
end

class Late < Emu::Mmc
  def limit = LIMIT
end

[Emu::Mmc.new.limits, Late.new.limit, Emu::Rom::DB[4], Emu::Cpu::Builder::OPTIONS, Emu::Ppu::Builder::OPTIONS, Emu::Cpu::Builder == Emu::Ppu::Builder]
