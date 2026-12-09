# Straight runs of literal loads in a class body and the main program, run by one mrbbc_lit_run call each: symbols,
# integers of every width (past the small range too), nil, true, false, strings (a frozen one too), nested hashes and
# arrays, a hash and an array long enough for HASHADD and ARYPUSH, copies between registers, and constants set.
module LitRuns
  TABLE = {
    1 => { name: :name, type: :string, default: "" },
    11 => { name: :start_term, type: :int, default: 5, enums: { 3 => :auto_start, 4 => :parallel, 5 => :called } },
    12 => { name: :need_flag, type: :bool, default: false, other: true, none: nil },
    13 => { name: :big, values: [-1, 0, 7, 127, 128, -129, 32767, -32768, 65536, 536870911, 536870912, -536870913, 2147483647, -2147483648, 4294967296] },
  }
  WIDE = { 1 => :s1, 2 => :s2, 3 => :s3, 4 => :s4, 5 => :s5, 6 => :s6, 7 => :s7, 8 => :s8, 9 => :s9, 10 => :s10, 11 => :s11, 12 => :s12, 13 => :s13, 14 => :s14, 15 => :s15, 16 => :s16, 17 => :s17, 18 => :s18, 19 => :s19, 20 => :s20, 21 => :s21, 22 => :s22, 23 => :s23, 24 => :s24, 25 => :s25, 26 => :s26, 27 => :s27, 28 => :s28, 29 => :s29, 30 => :s30, 31 => :s31, 32 => :s32, 33 => :s33, 34 => :s34, 35 => :s35, 36 => :s36, 37 => :s37, 38 => :s38, 39 => :s39, 40 => :s40, 41 => :s41, 42 => :s42, 43 => :s43, 44 => :s44, 45 => :s45, 46 => :s46, 47 => :s47, 48 => :s48, 49 => :s49, 50 => :s50, 51 => :s51, 52 => :s52, 53 => :s53, 54 => :s54, 55 => :s55, 56 => :s56, 57 => :s57, 58 => :s58, 59 => :s59, 60 => :s60, 61 => :s61, 62 => :s62, 63 => :s63, 64 => :s64, 65 => :s65, 66 => :s66, 67 => :s67, 68 => :s68, 69 => :s69, 70 => :s70 }
  LONG = [1000003, 2000006, 3000009, 4000012, 5000015, 6000018, 7000021, 8000024, 9000027, 10000030, 11000033, 12000036, 13000039, 14000042, 15000045, 16000048, 17000051, 18000054, 19000057, 20000060, 21000063, 22000066, 23000069, 24000072, 25000075, 26000078, 27000081, 28000084, 29000087, 30000090, 31000093, 32000096, 33000099, 34000102, 35000105, 36000108, 37000111, 38000114, 39000117, 40000120, 41000123, 42000126, 43000129, 44000132, 45000135, 46000138, 47000141, 48000144, 49000147, 50000150, 51000153, 52000156, 53000159, 54000162, 55000165, 56000168, 57000171, 58000174, 59000177, 60000180, 61000183, 62000186, 63000189, 64000192, 65000195, 66000198, 67000201, 68000204, 69000207, 70000210, 71000213, 72000216, 73000219, 74000222, 75000225, 76000228, 77000231, 78000234, 79000237, 80000240]
  NAMES = ["a", "b\0c", "\x01\x02", :sym, "a"]
  x = [1, 2, 3, 4]
  y = x
  COPY = [x, y, x.equal?(y)]
  NONE = 0
  ONE = 1
  TWO = :two
  THREE = "three"
end

TOP_A = 10
TOP_B = [TOP_A, :b]
TOP_C = nil
TOP_D = true

s = ["mutable", "mutable", "mutable", "mutable"]
s[0] << "!"
v = [:a, :b, :c, :d, 1.5, 3]
res = [LitRuns::TABLE, LitRuns::WIDE.size, LitRuns::WIDE[70], LitRuns::LONG.size, LitRuns::LONG.sum, LitRuns::NAMES, LitRuns::COPY, s, v, [LitRuns::NONE, LitRuns::ONE, LitRuns::TWO, LitRuns::THREE, TOP_A, TOP_B, TOP_C, TOP_D]]
res
