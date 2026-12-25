import can


class Ba2Error(can.CanError):
    """Something is wrong with the setup, the connection or the call."""


class NotAcknowledged(Ba2Error):
    """BA2 did not confirm that a frame was on the bus."""


class NotReceived(Ba2Error, AssertionError):
    """The expected message did not arrive. pytest counts it as a failed test."""
