def integer_error(value)
  value.__to_int
rescue TypeError => error
  [error.class, error.message]
end

[4.__to_int, (-2.75).__to_int, integer_error('12')]
