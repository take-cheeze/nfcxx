method = :freeze
value = [1]
value.__send__(method)
[value.frozen?, "s".__send__(:freeze).frozen?, [].freeze { 9 }.frozen?]
