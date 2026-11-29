# scan gives the matches: the strings of the whole matches, or the arrays of their groups (nil for a group that did not match).
["a1b2".scan(/\d/), "a1b2".scan(/([a-z])(\d)/), "abc".scan(//), "xyz".scan(/q/), "ab".scan(/a|/), "ab".scan(/(a)(x)?/)]
