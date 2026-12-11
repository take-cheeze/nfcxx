- CI: jobs no longer fail when the runner image's Microsoft apt source answers 403: a failed `apt-get update` is not an
  error (a failed install still is), and the source is removed before Playwright's `--with-deps`.
