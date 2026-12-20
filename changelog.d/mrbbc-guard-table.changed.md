- mrbbc: with shared dispatch, `RECV_GUARD` is a table of data (class name, method) that every send site can use, so a
  send to an unproven receiver runs its program method with no lookup: also for methods of classes that have `private`
  methods, of reopened classes (once the program has loaded), and for names natives define on other classes
  (`--native-owners=FILE`).
