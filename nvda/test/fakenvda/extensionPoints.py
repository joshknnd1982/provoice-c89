class Action:
    def __init__(self):
        self.handlers = []

    def register(self, f):
        self.handlers.append(f)

    def notify(self, **kw):
        for f in self.handlers:
            f(**kw)
