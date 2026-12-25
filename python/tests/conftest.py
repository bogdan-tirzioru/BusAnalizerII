import sys
from pathlib import Path

import pytest

import ba2

EXAMPLES = Path(__file__).parent.parent / "examples"


@pytest.fixture(params=["network.dbc", "network.arxml"])
def network(request):
    return ba2.Database(EXAMPLES / request.param)


@pytest.fixture
def pair():
    """J4 and J5 on a simulated bus, CAN FD."""
    settings = {"interface": "virtual", "data_bitrate": 2_000_000,
                "database": EXAMPLES / "network.dbc"}
    with ba2.open("J4", **settings) as j4, ba2.open("J5", **settings) as j5:
        yield j4, j5


linux_only = pytest.mark.skipif(not sys.platform.startswith("linux"), reason="Linux only")
