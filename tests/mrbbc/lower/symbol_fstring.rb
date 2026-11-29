# frozen_string_literal: true
word = "name"
a = :"#{word}_symbol"
[word.frozen?, a, a.to_s.frozen?, %i[one two]]
