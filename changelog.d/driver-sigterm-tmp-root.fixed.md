nfcxx no longer leaves its temporary directory behind when a second SIGTERM or SIGHUP arrives while it is being removed
(`timeout` signals its child and then the process group).
