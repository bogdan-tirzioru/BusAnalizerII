# ba2: Python tests with BusAnalyzer II (F45)

Tests that send and receive CAN and CAN FD through BA2, with signal names from
DBC and ARXML files (F19, F32). The same script runs on Linux and Windows, by
hand and in Jenkins.

State: 2026-12-25. Passed on the board on Linux, through `can0`/`can1` and by direct USB
(`interface="usb"`): 88,000 frames each between J4 and J5, none lost or wrong. On Windows 11 the same
checks passed on 2026-12-26.

| | Linux | Windows |
| --- | --- | --- |
| Way to BA2 | SocketCAN (`can0`, `can1`) | [python-can-gs-usb-fd](https://pypi.org/project/python-can-gs-usb-fd/), installed with the package |
| Receive | with any firmware since 2026-12-21 | needs firmware with the USB description for Windows, see [docs/WINDOWS.md](../docs/WINDOWS.md) |
| Send | with firmware from 2026-12-25 or later, see [docs/CAN_SENDING.md](../docs/CAN_SENDING.md) | the same |

## Install

Python 3.11 or newer, in the folder of the repository:

```bash
pip install ./python
```

Linux only: setting the bit rate needs root. The package uses `sudo -n ip link`,
so allow that without a password as described in [hil/README.md](../hil/README.md).
If it isn't allowed, the error shows the three commands to run by hand. Another
command than `sudo -n ip` can be set in `BA2_IP_CMD`.

## A test

```python
import ba2

def test_engine_reaches_the_speed():
    with ba2.open("J4", bitrate=1_000_000, data_bitrate=2_000_000,
                  database="network.dbc") as j4:
        j4.send("EngineData", {"EngineSpeed": 3000, "Gear": "First"})
        j4.wait_for("EngineStatus", {"State": "Running"}, timeout=0.5)
```

A complete one is [examples/test_engine.py](examples/test_engine.py). To try it
without a board, J4 and J5 are then on a simulated bus:

```bash
pip install pytest
BA2_INTERFACE=virtual pytest python/examples           # Windows: set BA2_INTERFACE=virtual
```

## Functions

`ba2.open(connector, ...)` opens `"J4"` or `"J5"`:

| Option | Meaning |
| --- | --- |
| `bitrate` | 1 Mbit/s if not given |
| `data_bitrate` | switches CAN FD on. Not given = classic CAN |
| `listen_only` | `True`: BA2 stays silent. Otherwise it acknowledges the frames of the others, so **all bit rates must be right, or it disturbs the bus** |
| `database` | DBC or ARXML file, or a list of files of the same bus |
| `serial` | which BA2, if several are connected. `ba2.devices()` lists them |
| `wait` | seconds to wait for BA2 to appear, for example after a reset |
| `interface` | `"virtual"` = without a board. `"usb"` = the Windows way on Linux |

On the open channel:

| Function | What it does |
| --- | --- |
| `send(name, {signal: value})`, `send(id, bytes)` | Sends one frame and waits until another node has acknowledged it. After 1 s: `NotAcknowledged` |
| `send_all(frames)` | The same for many frames, as fast as possible. `frame(...)` makes them |
| `wait_for(name or id, {signal: value}, timeout)` | Returns the first frame that fits. If none comes: `NotReceived`, a failed test, with a list of what came instead |
| `request(message, data, answer, ...)` | Sends, then waits for the answer. Answers from before the request don't count |
| `receive(timeout)` | The next frame, or `None` |
| `collect(seconds)` | All frames from now on, for this long |
| `clear()` | Drops the frames received so far |

A frame has `id`, `data`, `extended`, `fd`, `brs`, `remote`, `timestamp`, and with a
database `name` and `signals`.

Good to know:

- **Frames wait for you.** A channel receives all the time, from the moment it is
  open. `wait_for` starts with the oldest frame that nobody has read, and drops
  the ones that don't fit. Call `clear()` first if only new frames count.
- **Signals you don't give** are sent with the initial value of the file, or raw 0
  if it has none.
- **Values are compared as sent.** With 0.25 rpm per bit, 1000.3 fits 1000.25.
- **Without an acknowledge** BA2 repeats a frame until the channel is closed, so it
  can still go out after `NotAcknowledged`.
- **Closing** takes BA2 off the bus. On Linux it stays on when the interface was
  already up with the same settings, or when another program still uses it. In the
  second case nothing takes it off later: run `sudo ip link set dev can0 down`
  before the bus gets another bit rate.
- **Several programs** can use a channel at once on Linux, with the same settings.
  Other settings are refused while a program uses it.
- **Times** (`frame.timestamp`) are measured by BA2 to 1 µs, also those of sent frames, see
  [docs/FRAME_TIMES.md](../docs/FRAME_TIMES.md). With older firmware they come from the PC;
  `channel.exact_times` tells which.
- All errors are `ba2.Ba2Error`. Everything else of python-can is at `channel.bus`.

## Command

```bash
ba2 devices
ba2 send J4 123 11223344
ba2 send J4 EngineData EngineSpeed=3000 -d network.dbc --answer EngineStatus
ba2 receive J5 --seconds 5 -d network.arxml
ba2 check
```

`ba2 check` sends all kinds of frames from J4 to J5, back, and both at once, at
classic 1M, FD 1M/2M, classic 500k and FD 1M/5M, and compares every frame and its times. J4 and
J5 must be on one bus with nobody else sending, so stop the CAN generator first.

`--json` gives one JSON object per line. Exit code 0 = all right, 1 = failed, 2 =
setup problem. `ba2 receive` only listens, unless `--acknowledge` is given.

## Limits

- Bus errors, bus-off and frames that BA2 lost are not reported to the PC yet
  (F8, F9).
- Not included yet: cyclic messages (F3), container messages (F33), checksums and
  counters (F21), BLF files (F7).
- `interface="usb"` on Linux takes BA2 away from the Linux driver. `can0` and `can1`
  come back when it is plugged in again.
- With direct USB (always on Windows) only one program can use a BA2 at a time.

## Tests of the package

```bash
pip install -e "./python[test]"
cd python && BA2_INTERFACE=virtual pytest
```

They run on GitHub for Windows and Linux (`.github/workflows/python.yml`). To run
the one with real Linux sockets by hand:
`sudo modprobe vcan && sudo ip link add vcan0 mtu 72 type vcan && sudo ip link set vcan0 up`.
