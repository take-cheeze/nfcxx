# the options are checked before the receiver is: an invalid option of a frozen String is the ArgumentError
"i".freeze.downcase!(:bogus)
