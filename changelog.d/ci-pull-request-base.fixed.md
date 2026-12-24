- CI: a pull request's changed files are taken from the main it was merged into (`HEAD^1`), not from the event's older
  base commit, which counted other people's merges as part of the change.
