import can


class Ba2Error(can.CanError):
    """Something is wrong with the setup, the connection or the call."""


class NotAcknowledged(Ba2Error):
    """BA2 did not confirm that a frame was on the bus."""


class FramesLost(Ba2Error):
    """BA2 did not bring all frames of the bus to the PC, so what a test sees has a gap.
    Raised once, at the place of the gap. Reading can go on after it."""

    def __init__(self, text: str, count: int):
        super().__init__(text)
        self.count = count


class PlaybackEnded(Ba2Error):
    """BA2 ended a playback before its last frame. The text says why."""


class NotReceived(Ba2Error, AssertionError):
    """The expected message did not arrive. pytest counts it as a failed test."""
