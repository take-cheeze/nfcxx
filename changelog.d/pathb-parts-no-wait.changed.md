- A large unit's parts no longer wait for each other where they need not: a part with no exception tables (every part of
  a C unit) does not wait for the other parts' nothrow facts, the parts' `objcopy` steps run side by side, and the step
  that starts them loads no RubyGems. With the wait gone more parts pay: a unit gets 16 parts instead of 8 on 16 processors
  or more. `nfcc -c sqlite3.c` takes 1.94 s where it took 2.16 on 32 processors (another object: the cuts moved).
