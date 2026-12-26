# BA2 watches itself: version, status, errors, restart

F8 (lost frames), F9 (bus errors), F12 (non-stop operation), F13 (version and status), F28
(restart by command), F29 (supervision), F30 (reset reason), F31 (local time) and F49 (bus load) of
the [feature list](FEATURE_LIST.md).

State: 2026-12-26. Tested on the board, Windows 11 and the J-Link: crashes and hangs in both builds,
100 % load at 1M/5M (0 of 860,000 frames lost, processor load 44 %), 92,630 frames per channel lost
on purpose and all of them reported, bus-off 48 times, bus load within 0.2 points. The production build
restarted 20 of 20 times by command, about 1 s each, and ran 77 minutes at 31 % bus load (50 on the generator): 9.9 million
frames per channel, none lost. On Linux: the Jenkins profiles and the station test, bus states, bus-off
18 times, a real loss of 31,927 of 780,550 frames reported exactly, crashes and hangs in both builds. **Not yet
tested: faults of the HyperRAM and the supply on the board, a 72 h run.**

## Ask BA2

| | PC (Windows and Linux) | Console, 115200 baud | Python |
| --- | --- | --- | --- |
| Firmware and board | `ba2 version` | `version` | `ba2.version()` |
| State of all parts | `ba2 status` | `status` | `ba2.status()` |
| Error log | `ba2 errors` | `errors` | `ba2.errors()` |
| Restart | `ba2 restart` | `reset` | `ba2.restart()` |
| Bus load | `ba2 load J4 --bitrate 500k` | | `channel.load()` |

- `--json` gives output for programs. `ba2 restart` waits until BA2 is back.
- The commands work while channels are open, also in another program. A restart cuts them off.
- On Linux they need the rule in [hil/udev](../hil/udev/99-busanalizer-usb.rules), not root.
- `version` has the git commit in builds from Jenkins. A build by hand says `unknown`.

## Two builds

`BA2_PRODUCTION` in `main.h`, or `BA2_PRODUCTION=1` in `FIRMWARE_DEFINES` of the Jenkins job:

| | Development (0, the default) | Production (1) |
| --- | --- | --- |
| Fatal error or crash | Stops. The debugger can look at it, and version, status, errors and restart still work over USB and on the console | Restarts at once |
| Program hangs for 2 s | Stops | Restarts |
| Interrupts hang too | Nothing answers. Use the debugger or unplug it | The watchdog restarts it after 4 s |
| Start fails 3 times in a row | | Next tries once a minute |
| A part fails | Stops | Restarts the part, and BA2 if that isn't enough |

A program that has a channel open hears of the stop: the next call fails with `BA2 stopped after a
fault`, and so does opening a channel on a stopped BA2. Linux shows the interface as `BUS-OFF`.

Neither hides an error: each one is in the error log, with what BA2 did about it. `version` tells
which build it is, so a station can refuse the wrong one.

## What is supervised

| Part | An error is | What BA2 does |
| --- | --- | --- |
| CAN | Bus-off | Joins again after 100 ms (both builds) |
| CAN | A frame waits for more than 1 s, or the line is dominant all the time | Reports it |
| CAN | Frames were lost | Reports it, also in the frame stream |
| CAN | The controller stopped by itself | See the two builds |
| USB | The PC doesn't collect its frames for 5 s | Reports it and keeps them in the buffer |
| USB | Connected, but no USB frames for 4 s | See the two builds. The PC sees BA2 unplugged and plugged in |
| HyperRAM | Wrong checksum of a stored block | Drops the block and reports the frames as lost |
| HyperRAM | A copy fails, or the test area (every 5 s) reads back wrong | Reports it |
| HyperRAM | 5 of these errors in a minute | Faulty, see the two builds |
| 3.3 V | Outside 3.1 to 3.5 V, or a short dip below about 2.8 V | Reports it |
| Temperature | The chip has 90 °C | Reports it |
| Temperature | The chip has 105 °C, the limit at 528 MHz | Stops sending until it is below 85 °C |

A silent bus isn't an error. `status` tells how long it has been silent. The 5 V and the isolated
5 V of J5 can't be measured on Rev B.

## Error log and reset reason

BA2 keeps the last 32 errors, the reset reasons and their counts in RAM that survives a restart, but
not a loss of power: Rev B has no battery. The same error within 1 s of the last one only counts up.
Every start that isn't a power-up is a line in the log. Reasons: power on, supply dip, reset pin,
program hung (with the part of the main loop), command over USB or console, fatal error and crash (with the
address in the program), supervision (with the part).

The PC sets BA2's time each time the package opens a channel. Before that the log says that the time
isn't set and gives the time since the start. The time survives a restart. It drifts by 1 to 2 s a day
while no channel is opened. Frame times are another clock that never jumps, see
[FRAME_TIMES.md](FRAME_TIMES.md).

A [playback](BLF_PLAYBACK.md) that ends early is a line in the log too, with the reason.

## Lost frames and bus errors on the PC

BA2 puts them in the frame stream, at the place where they happened, as SocketCAN error frames.

**In the `ba2` package:** a lost frame makes the next `wait_for`, `receive` or `collect` fail with
`FramesLost`, so a test never blames the ECU for it. `ba2.open(..., allow_loss=True)` only counts them
in `channel.lost`. Bus errors never fail a test by themselves: see `channel.bus_errors`,
`channel.last_bus_error`, `channel.state` (`active`, `warning`, `passive`, `bus-off`) and
`channel.states` (how often it got into each).

**On Linux:** `candump -e can0`. Bus states always come. Single bus errors come after
`ip link set can0 type can ... berr-reporting on`, at most about 1000 a second for each channel.
`ip -details -statistics link show can0` shows the state and the counters. A loss also counts as
`rx_over_errors`. The column `bus-errors` of `ip` stays 0, because the Linux driver doesn't count them:
`ba2 status` has the number. Older versions of `candump` print `Error class 0x2a8 is invalid`; the frame
is right, they only don't know the counter flag.

**A busy Linux PC** can lose frames too, when a program doesn't get to read for a long time. Linux drops
them without a word, so the package counts them and reports them with `FramesLost` as well (`the PC was
too busy`). Many PCs allow only a small buffer. `sudo sysctl net.core.rmem_max=8388608` gives the 8 MB
that the package asks for; a file in `/etc/sysctl.d` keeps it after a restart of the PC.

The state belongs to the session: the error counters of an earlier one are cleared when both channels
were off, and not reported otherwise. Only a channel that sends while the other one stays open can
start as `warning` or `passive`, because it really is.

The number of lost frames can be too high or too low when the HyperRAM damaged a block, because the
damaged block can't tell what was in it.

## Bus load

The PC adds up the exact length of each frame, with its stuff bits and at both bit rates. Frames
destroyed by a bus error aren't in it. The time on the bus counts, not when the PC got the frame, if BA2
sends exact times.

## Limits

- Not supervised: the SD card, the USB data on its way to the PC beyond the USB checksum, and data in
  the internal RAM.
- A trigger recording or an SD log also has the bus states and losses. Damaged records are missing in
  the log of `tools/ba2_capture.py`, which says how many. The part of the HyperRAM that waits for the
  SD card has no checksum.
- The development build doesn't start the watchdog.

## In the firmware

| File | What |
| --- | --- |
| `fault_log.c` | Error log, reset reason, fatal errors |
| `health.c` | Version, status, voltage, temperature, watchdog, hang, console commands |
| `ba2_clock.c` | Time of day |
| `can_sniffer.c`, `can_tx.c`, `can_buffers.c`, `gs_usb_app.c` | Supervision of their own part, error frames |

USB vendor requests to the device: `0x65` version, `0x66` status, `0x67` errors, `0x68` restart, `0x69`
time. The structures are in `health.h` and `fault_log.h`, and are read by `python/ba2/control.py`.
Version, status, errors and restart are handled in the USB interrupt, so they also work while the main
program hangs.

Tests without a board: `tests/health/run.sh`, `tests/can_buffers/run.sh`, `tests/can_tx/run.sh`.
