# Integer#truncate and Float#truncate with digits (mrbbc_core_more): toward zero, to ndigits decimal places
r = []
r << 12345.truncate(-2) << -12345.truncate(-2) << 12345.truncate(2) << 12345.truncate(0) << 99.truncate(-2)
r << 1.2345.truncate(2) << -1.2345.truncate(2) << 1.5.truncate(0) << -1.5.truncate(0)
r << 12345.6.truncate(-2) << -12345.6.truncate(-2) << 0.0.truncate(2) << 0.0.truncate(0)
r << 2.5.truncate(1) << 0.29.truncate(2) << 1.1.truncate(1) << 123.456.truncate(1)
r << 1.0e-5.truncate(3) << 1.5.truncate(30) << 7.truncate(-1)
r << 9223372036854775807.truncate(-18) << 1234.truncate(-30)
r << 1.23456789.truncate(5) << -0.5.truncate(0)
r
