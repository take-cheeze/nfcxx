class ParseError < StandardError; end
class DetailedParseError < ParseError; end
module Errors
  class Nested < RuntimeError; end
end
AliasError = ParseError
[StandardError.superclass == Exception, RuntimeError.superclass == StandardError, ParseError.superclass == StandardError, DetailedParseError.superclass == ParseError, Errors::Nested.superclass == RuntimeError, AliasError == ParseError, Exception.class == StandardError.class]
