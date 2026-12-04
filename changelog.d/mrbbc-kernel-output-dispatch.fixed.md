- mrbbc keeps implicit `print` and `puts` calls working when another class defines
  those methods, dispatching receiver overrides before falling back to Kernel output.
