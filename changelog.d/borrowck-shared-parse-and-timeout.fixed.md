- `-fborrowck`: a front end that runs over `--timeout` for the check is a note, not a failed build. A compile that ended before
  the check's IR was written no longer makes the check parse the file again, which made large files much slower to build.
