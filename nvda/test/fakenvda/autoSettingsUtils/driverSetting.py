class DriverSetting:
    def __init__(self, id, displayNameWithAccelerator, availableInSettingsRing=False, **k):
        self.id = id


class NumericDriverSetting(DriverSetting):
    pass


class BooleanDriverSetting(DriverSetting):
    pass
