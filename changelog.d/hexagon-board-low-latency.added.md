- `tools/hexagon-llm/common/board_low_latency.sh`: run as root on the Radxa Dragon Q8B after the worker starts. Each FastRPC
  call to the cDSP cost about 2.5 ms beyond the DSP's own time, mostly the Arm CPUs leaving deep idle (1.26 ms exit latency)
  while the worker waited for the reply. The script puts the cDSP's reply interrupt, the NIC's interrupts and the worker on
  one CPU and turns off that CPU's deep idle. PLaMo 3 single-sentence decode goes from 0.104-0.109 to 0.098-0.099 s/token,
  with the same output tokens.
