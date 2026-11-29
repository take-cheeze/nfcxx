# split with a Regexp: a group is included, a group that did not match is left out, and the trailing empty fields go.
["a, b,c".split(/,\s*/), "abc".split(//), "a1b2".split(/(\d)/), "a,b,,c,,".split(/,/), " a b ".split(/ /), "a1b".split(/(x)?\d/)]
