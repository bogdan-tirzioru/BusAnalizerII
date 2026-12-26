# Playing log files (F4, F5)

State: 2026-12-26. Passed on the board on Linux, see [Measured](#measured-on-the-board). Not yet run on
Windows.

BA2 plays a recorded log file on J4 and J5. The PC loads the frames into the RAM
of BA2, and BA2 itself starts each one at its microsecond. Windows, Linux and USB
have no part in the timing. The messages that the real ECU sends can be left out.

```bash
ba2 play drive.blf --bitrate 500k --data-bitrate 2M -d network.dbc --leave-out-ecu Engine
```

It plays BLF files and every other format that python-can reads (ASC, TRC, MF4 with
its extra packages, candump logs). Another node must be on the bus to acknowledge the
frames, and all nodes need the same bit rates.

## Which frames are played

| Option | Meaning |
| --- | --- |
| `--map 1=J4` | Channel 1 of the file goes to J4. Can be repeated. Default: 1=J4, 2=J5 |
| `-d [J4=]FILE` | DBC or ARXML file, to use names below |
| `--leave-out 1A3`, `--leave-out EngineData` | Without this message, by ID in hex or by name. `J4:EngineData` for one connector only |
| `--leave-out-ecu Engine` | Without all messages that this ECU sends |
| `--only EngineData` | Nothing but these messages |
| `--show` | Only say what would be played. Needs no BA2 |

**Leave out everything the real ECU sends.** Two nodes that send the same ID at the same
time disturb each other until one leaves the bus.

Error frames in the file are not played. The time between two frames stays as it was
recorded, also across the two channels.

## Start from Jenkins

Loading takes time and has an unknown length, so it is a step of its own. The start is then
one short command:

```groovy
sh 'nohup ba2 play drive.blf --wait-for-start --json > play.txt 2>&1 &'   // loads and waits
// ... prepare the test ...
sh 'python3 python/ba2/play_start.py'                                      // starts at once
```

`ba2 play-start` does the same as `play_start.py`, but Python needs longer to load it. Both wait
up to 10 s for the file to be loaded, and return when BA2 plays. `ba2 play-stop` ends a playback. Jenkins
stops programs that a step leaves behind, unless `JENKINS_NODE_COOKIE=dontKillMe` is set for them.
The two steps must run as the same user on the same PC; if they have different folders for
temporary files, set `BA2_PLAY_DIR` to the same folder for both.

In a Python test nothing extra is needed:

```python
with ba2.open("J4", 500_000, 2_000_000) as j4:
    with ba2.Playback("drive.blf", {1: j4}, leave_out=[0x1A3]) as playback:    # loads it
        playback.start()
        answer = j4.wait_for("EngineStatus")      # the played frames can be received too
        result = playback.wait()
```

## How exact it is

- The first moment of the file is 30 µs after BA2 gets the start command.
- BA2 requests each frame at its microsecond. The bus starts it with the next bit.
- At FD 1M/5M the first frame after a pause can have a bus error, a fault of the board
  ([HW-019](HW_ISSUES.md)). The controller repeats it, so it and the frames right behind it come some
  10 µs late.
- After the playback `ba2 play` prints how late the frames started, per channel, measured by
  the CAN controller. This is the truth about this playback, not an estimate.
- A frame can't start while another one is on the bus. It then starts right after it, so frames
  that the real ECU or the test program sends in between move played frames by the length of a
  frame. When a frame would be later than `--max-late` (100 ms), the playback ends with an error.
- Some programs write the end of a received frame into the log, others its start. `ba2 play` finds
  out from the gaps in the file and says which. `--stamps start` or `--stamps end` sets it. Played
  with the wrong one, each frame is off by its own length.

## Long files

BA2 holds 51,600 frames, which is 5 s at full load of both channels at FD 1M/5M and minutes with
usual traffic. Longer files are refilled while it plays. If the PC does that too late, the
playback ends with an error. The result shows how many frames were left in RAM at the worst moment.

## When it ends early

Nothing is left out silently. The playback ends, `ba2 play` returns exit code 1 and says why:
nobody acknowledges, no room on the bus, bus-off, the PC did not refill in time, damaged data,
channel closed, or stopped by command. BA2 also keeps it in its own error log (`ba2 errors`),
except for a stop by command.

## Limits

- The clock is BA2's crystal. Against the PC it drifted by 3.5 ms per minute on our board, so an
  hour of playback can end about 0.2 s earlier or later than on the PC's clock.
- The playback uses the memory of the SD card log, so the two exclude each other.
- Only one playback at a time, on J4, J5 or both.
- Bus errors in the file are not reproduced. Frames are sent as valid ones, without the ESI bit.
- Firmware with `BA2_ENABLE_PLAYBACK=0`, `BA2_ENABLE_CAN_TX=0` or without HyperRAM can't play.

## In the firmware

`can_play.c` keeps the frames in the HyperRAM and the next ones in internal RAM, each block with
a checksum. Two frames per channel already wait in the CAN controller. A timer interrupt, which
nothing else in BA2 can delay, requests each one at its microsecond. `CAN_SENDING.md` describes
sending from the PC, which goes on during a playback.

## Measured on the board

Rev B #1 on Linux, 2026-12-26, J4 and J5 on one bus, each receiving what the other one plays:

| Test | Result |
| --- | --- |
| 10,000 to 13,000 frames with pauses, classic 1M and FD 1M/2M | Each frame starts 1 to 2 µs after its time. Received within 1.2 µs of the recorded distance |
| The same at classic 500k, where one bit takes 2 µs | 2 to 4 µs, received within 1.2 µs |
| The same at FD 1M/5M | As at 1M, except the first two frames: 38 and 16 µs late (HW-019) |
| BA2's own part of the delay | 0 µs in all these runs, also with the bus full |
| Full bus at FD 1M/5M, 768,296 frames in 60 s | Every frame once, loaded in 3.4 s, never fewer than 47,712 frames in RAM |
| The PC pauses for 1.5 s in it | Complete, at least 32,304 frames in RAM |
| The PC pauses for 6 s | Ends with "the PC did not refill BA2's RAM in time" |
| The generator adds 50 % load at FD 1M/5M | Complete, frames wait for the bus up to 4.9 ms |
| Start command | 0.12 to 0.23 ms in the program. As a step of its own: `play_start.py` 0.03 s, `ba2 play-start` 0.13 s |

## Tests

`hil/playback_check.py` plays files between J4 and J5 and compares every frame and its time, on
Windows and Linux; `hil/station.py` includes it. Without a board: `tests/can_tx/run.sh`,
`tests/can_buffers/run.sh` and `python/tests/test_playback.py`.
