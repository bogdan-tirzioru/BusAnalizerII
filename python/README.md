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
| `allow_loss` | `True`: frames that BA2 or the PC lost are only counted. Otherwise they fail the test with `FramesLost` |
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
| `load(seconds)` | How full the bus is: 0.0 = quiet, 1.0 = no pause between frames |
| `lost`, `bus_errors`, `state` | Frames that BA2 lost, errors on the bus, and `active`, `warning`, `passive` or `bus-off` |

`ba2.version()`, `ba2.status()`, `ba2.errors()` and `ba2.restart()` ask BA2 itself, see
[docs/HEALTH.md](../docs/HEALTH.md).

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

## An emulated ECU

The BA1 board can play the ECU (F52), so a test can be tried before there is a real
one. The messages come from the same DBC or ARXML file:

```python
with ba2.EmulatedEcu("network.dbc", data_bitrate=2_000_000) as ecu:
    ecu.copy("EngineData", "EngineSpeed", "EngineStatus", "MeasuredSpeed")
    ecu.set_when("EngineData", "EngineSpeed", ">", 0, "EngineStatus", "State", "Running")
    ecu.answer("EngineData", "EngineStatus", delay=0.005)
    ecu.send_every("EngineLog", 0.1, counter="Counter")
    ecu.start()
```

| Function | What the ECU does |
| --- | --- |
| `message(name, {signal: value})` | Sets the values of a message it sends, also while it runs |
| `send_every(name, seconds, counter=signal)` | Sends it in cycles. The counter goes up by 1 each time |
| `copy(received, signal, message, target)` | Copies a received signal to a sent one with the same scaling |
| `set_when(received, signal, ">", value, message, target, new)` | Sets a signal when a received one fits: `=` `!=` `<` `<=` `>` `>=` |
| `answer(received, message, delay, when=(signal, ">", value))` | Sends a message this long after another one has arrived. Enter it after its `copy` and `set_when` |
| `missing(message)`, `late(message, seconds)`, `wrong(message, signal, value)` | Faults, with `times=` only for the next messages. `no_fault(message)` ends them |
| `restart(seconds)` | Leaves the bus at once and comes back with the first values |
| `start()`, `stop()`, `status()` | `status()` has counters such as `answers` and `dropped` |

- BA1 needs the `generator_CAN` firmware with the emulated ECU, from the
  [BusAnalizer repository](https://github.com/bogdan-tirzioru/BusAnalizer/tree/master/generator_CAN).
  It is found by its USB name. Set `port=` or `BA1_PORT` for another port.
- While BA1 is the ECU it isn't the CAN generator. Opening it stops the generator.
- Only one program can use BA1 at a time.
- Bit rates: 125k, 250k, 500k, 1M, with CAN FD data at 1M, 2M, 4M, 5M.
- It can't use floating point or multiplexed signals, and has no checksums yet (F21).
- The emulated ECU follows our own reading of the standards. A real ECU is still
  needed at the end.

[examples/test_emulated_ecu.py](examples/test_emulated_ecu.py) tests all of it with both
boards. It passed on Windows (three runs with 52 tests each, none failed) and on Linux on 2026-12-26. With BA2's exact times an answer that was set to 20 ms comes 20.1 to
20.3 ms after the start of the request. With older firmware the times come from the PC, which saw it
after 11 to 31 ms. `ba2 ecu status` sends a single command to BA1.

## Command

```bash
ba2 devices
ba2 send J4 123 11223344
ba2 send J4 EngineData EngineSpeed=3000 -d network.dbc --answer EngineStatus
ba2 receive J5 --seconds 5 -d network.arxml
ba2 check
ba2 load J4 --bitrate 500k
ba2 play drive.blf --bitrate 500k -d network.dbc --leave-out-ecu Engine
ba2 version          # also: status, errors, restart
```

`ba2 check` sends all kinds of frames from J4 to J5, back, and both at once, at
classic 1M, FD 1M/2M, classic 500k and FD 1M/5M, and compares every frame and its times. J4 and
J5 must be on one bus with nobody else sending, so stop the CAN generator first.

`ba2 play` plays a log file with BA2's own timing, `ba2.Playback` does it in a test: see
[docs/BLF_PLAYBACK.md](../docs/BLF_PLAYBACK.md).

`--json` gives one JSON object per line. Exit code 0 = all right, 1 = failed, 2 =
setup problem. `ba2 receive` only listens, unless `--acknowledge` is given.

## Limits

- Bus errors, bus-off and lost frames are reported by firmware 0.2.0 or later.
- Not included yet: cyclic messages (F3), container messages (F33), checksums and
  counters (F21), writing BLF files (F7).
- `interface="usb"` on Linux takes BA2 away from the Linux driver. `can0` and `can1`
  come back when it is plugged in again.
- With direct USB (always on Windows) only one program can use a BA2 at a time.

## Tests of the package

```bash
pip install -e "./python[test]"
cd python && BA2_INTERFACE=virtual pytest
```

The test of the emulated ECU can also run the C code of its firmware on the PC (needs
gcc): set `BA1_REPO` to the folder of the BusAnalizer repository.

They run on GitHub for Windows and Linux (`.github/workflows/python.yml`). To run
the one with real Linux sockets by hand:
`sudo modprobe vcan && sudo ip link add vcan0 mtu 72 type vcan && sudo ip link set vcan0 up`.
