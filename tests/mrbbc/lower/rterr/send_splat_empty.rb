class Op
  def run(*args)
    __send__(*args)
  end
end

Op.new.run
