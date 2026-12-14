import sys
import traceback


class _Log:
    def debugWarning(self, msg, exc_info=False):
        print("WARN", msg, file=sys.stderr)

    def error(self, msg, exc_info=False):
        print("ERROR", msg, file=sys.stderr)
        traceback.print_exc()


log = _Log()
