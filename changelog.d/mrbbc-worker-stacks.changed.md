- mrbbc's worker threads (`ThreadRactor`) run on stacks kept from earlier workers: starting one no longer faults in every page
  of the thread's own state (3.3 MB for nfld, 1.3 ms a thread). `-DMRBBC_WORKER_STACKS_KEPT=0` turns it off.
