// The PLL for Verilator: the testbench already clocks at the output's rate.
module rPLL #(parameter FCLKIN = "", IDIV_SEL = 0, FBDIV_SEL = 0, ODIV_SEL = 8, DEVICE = "") (
    input CLKIN, CLKFB, RESET, RESET_P, input [5:0] FBDSEL, IDSEL, ODSEL, input [3:0] PSDA, DUTYDA, FDLY,
    output CLKOUT, LOCK, CLKOUTP, CLKOUTD, CLKOUTD3);
  assign CLKOUT = CLKIN;
  assign LOCK = 1'b1;
  assign {CLKOUTP, CLKOUTD, CLKOUTD3} = 3'b0;
endmodule
