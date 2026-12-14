from extensionPoints import Action

synthIndexReached = Action()
synthDoneSpeaking = Action()


class VoiceInfo:
    def __init__(self, id, displayName, language=None):
        self.id, self.displayName, self.language = id, displayName, language


class _Meta(type):
    """Turns _get_x/_set_x into properties, like NVDA's AutoPropertyObject."""
    def __new__(m, name, bases, ns):
        cls = type.__new__(m, name, bases, ns)
        for k in list(ns):
            if k.startswith("_get_"):
                n = k[5:]
                setattr(cls, n, property(ns[k], ns.get("_set_" + n)))
        return cls


class Setting:
    def __init__(self, id, *a, **k):
        self.id = id


class SynthDriver(metaclass=_Meta):
    @classmethod
    def VoiceSetting(cls):
        return Setting("voice")

    @classmethod
    def RateSetting(cls, minStep=1):
        return Setting("rate")

    @classmethod
    def PitchSetting(cls, minStep=1):
        return Setting("pitch")

    @classmethod
    def InflectionSetting(cls, minStep=1):
        return Setting("inflection")

    @classmethod
    def VolumeSetting(cls, minStep=1):
        return Setting("volume")

    def __init__(self):
        pass

    def terminate(self):
        pass

    def _get_availableVoices(self):
        return self._getAvailableVoices()
