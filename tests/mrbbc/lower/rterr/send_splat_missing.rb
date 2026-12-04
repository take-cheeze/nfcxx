class Op
end

args = [:missing, 1, 2]
Op.new.__send__(*args)
