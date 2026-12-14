"""Stand-in for NVDA's nvwave: records fed audio and plays it at 50x real time."""
import threading
import time

LOG = []  # (kind, value)


class WavePlayer:
    def __init__(self, channels, samplesPerSec, bitsPerSample, outputDevice=None, **kw):
        assert channels == 1 and bitsPerSample == 16
        self.rate = samplesPerSec
        self.q = []
        self.cv = threading.Condition()
        self.paused = False
        self.stopped = 0
        self.audio = bytearray()

    def feed(self, data, size=None, onDone=None):
        if not isinstance(data, (bytes, bytearray)):
            raise TypeError("bytes expected")
        with self.cv:
            self.q.append((bytes(data), onDone))
        self._play()

    def _play(self):
        while True:
            with self.cv:
                if not self.q:
                    return
                data, cb = self.q.pop(0)
            self.audio += data
            LOG.append(("audio", len(data)))
            time.sleep(len(data) / 2 / self.rate / 50.0)
            if cb:
                cb()

    def idle(self):
        self._play()
        LOG.append(("idle", None))

    def stop(self):
        with self.cv:
            self.q = []
            self.stopped += 1
        LOG.append(("stop", None))

    def pause(self, switch):
        self.paused = switch
        LOG.append(("pause", switch))

    def close(self):
        pass
