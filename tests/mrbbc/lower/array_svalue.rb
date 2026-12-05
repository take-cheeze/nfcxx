empty = []
one = [false]
many = [1, 2]
result = [empty.__svalue, one.__svalue, many.__svalue.equal?(many), [nil].__svalue,
 [[3]].__svalue, one.__send__(:__svalue), [empty, one, many].map(&:__svalue)]

result
