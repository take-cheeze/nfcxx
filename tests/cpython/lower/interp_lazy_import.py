# Modules the program imports only as it runs, by names it makes then: pycc does not compile them, and they run on the
# interpreter (without PYC_STRICT). datetime's strptime imports _strptime from C, lazily, as well.
import datetime
import importlib


def lazy(parts):
    mod = importlib.import_module("".join(parts))
    return mod.__name__, mod.SequenceMatcher(None, "abcd", "bcde").ratio()


when = datetime.datetime.strptime("2024-02-29 13:45", "%Y-%m-%d %H:%M")
result = (lazy(["diff", "lib"]), when.isoformat(), type(when).__module__)
