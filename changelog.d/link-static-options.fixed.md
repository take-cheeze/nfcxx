- nfcxx: `-static-pie`, `-static-libgcc`, `-static-libstdc++`, `-no-pie`, `-shared-libgcc`, `-nostartfiles`, `-nodefaultlibs`,
  `-nostdlib` and `-nolibc` with C++ inputs on the gcc back end, which refused them. On Path B `-static-libgcc` and
  `-static-libstdc++` left the libraries shared and `-static-pie` did not link; all three now work, and `-static` does on every
  route of the driver.
