# Exact frame times (F10)

State: 2026-12-26. Passed on the board on Windows 11 and Linux, and on a simulated bus.

BA2 measures when each frame started on the bus and sends this time to the PC
with the frame. The delay of USB, Windows or Linux is no longer in it. This
holds for received frames and for the ones BA2 sends itself.

- **Resolution:** 1 µs. The CAN controller takes the time at the start of the
  frame, from a timer (TIM3) that runs from BA2's crystal.
- **One clock for J4 and J5.** Times of both channels can be compared directly.
- **Shown as date and time of the PC.** The PC reads BA2's clock once, when the
  first channel is opened. That moment can be off by the time of a USB request,
  usually well under 1 ms. It is the same offset for all frames.
- **No drift correction.** Afterwards BA2's crystal counts. Against the clock of
  the PC it drifted by 3.5 ms per minute on our board, so about 0.2 s per hour. Closing and opening both
  channels sets it again. Don't use the times to compare two BA2s (F51).

## Python, on Windows and Linux

Nothing to switch on. `frame.timestamp` is the time of BA2:

```python
sent = j4.send("EngineData", {"EngineSpeed": 3000})
answer = j4.wait_for("EngineStatus")
assert answer.timestamp - sent.timestamp < 0.010         # response time

log = [f.timestamp for f in j4.collect(2.0) if f.name == "EngineLog"]
cycles = [b - a for a, b in zip(log, log[1:])]           # cycle times
```

`j4.exact_times` is `False` with an older firmware, which has no times of its
own. The times then come from the PC and can be wrong by many milliseconds. A
test with close limits should check it first.

`ba2 check` compares the times too: J4 and J5 see each frame at the same moment,
so their times must agree within 5 µs.

## Linux tools

`candump -H can0` shows the times of BA2, `candump can0` those of the PC.
`ethtool -T can0` lists `hardware-receive` when the firmware sends times.
SavvyCAN shows the times of the PC.

## Limits

- Timeouts such as `wait_for(..., timeout=0.1)` run on the PC and are as inexact
  as before. Give them some room and check the difference of the times.
- `python-can` alone, without the `ba2` package, uses the times of the PC on
  Linux.
- Firmware without HyperRAM (`BA2_ENABLE_HYPERRAM=0`) sends no times.
- When a frame leaves is still decided by the PC. Exact sending:
  [BLF_PLAYBACK.md](BLF_PLAYBACK.md).

## In the firmware

BA2 offers the gs_usb feature "hardware timestamp". A PC program that asks for it
when it starts a channel gets 4 more bytes behind the data of each frame: the
time in µs, lower 32 bits. It starts again from 0 after 72 minutes, which the PC
side takes into account. Request 6 returns the time now.

A frame record keeps only 16 bits (65 ms). The full time comes from the event
records between the frames, at least every 20 ms of traffic. If BA2 must drop
frames because the PC takes none for too long, it drops up to the next event
record, so that no frame gets a wrong time.

## Measured on the board

Rev B #1 on Windows 11, 2026-12-26:

| Test | Result |
| --- | --- |
| `ba2 check`, classic 1M and 500k, FD 1M/2M and 1M/5M | Nothing lost, J4 and J5 at most 1.2 µs apart |
| Full load, FD 1M/5M, 61 s | 420,000 frames per channel, none lost, at most 1.2 µs apart, times never run backwards |
| Emulated ECU on BA1, answer set to 20 ms, 1000 times | 20.141 to 20.174 ms after the start of the request |
| Its message every 10 ms, 60 s | 9.80 to 10.21 ms, one message per second about 0.2 ms late (cause not known) |
| 2 minutes of silence | Next frames have the right time |

On Linux, the same day: `ba2 check` at the four bit rates with nothing lost and J4 and J5 at most
1.2 µs apart, the answers of the emulated ECU after 20.14 to 20.29 ms, and `ethtool -T can0` lists
`hardware-receive`.

The restart of the counter after 72 minutes doesn't show in the times (77 minutes on Windows, 2026-12-26).
J4 and J5 differed by 1.2 µs at most in that run.

Tests without the board: `tests/can_tx/run.sh`, `tests/can_buffers/run.sh` and
`python/tests`.
