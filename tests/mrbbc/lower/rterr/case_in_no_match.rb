# a case/in with no else whose clauses all fail: MATCHERR raises NoMatchingPatternError
def classify(v)
  case v
  in Integer then :int
  end
end
classify("text")
