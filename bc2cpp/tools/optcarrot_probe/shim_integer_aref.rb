unless 0.respond_to?(:[])
  class Integer
    def [](i)
      (self >> i) & 1
    end
  end
end
