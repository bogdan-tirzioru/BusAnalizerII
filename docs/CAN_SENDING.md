# Sending CAN frames (F1)

State: 2026-12-25. Passed on Rev B board #1 (Jenkins builds 215 to 217): J4 to J5,
J5 to J4 and both at once at classic 1M, FD 1M/2M, classic 500k and FD 1M/5M,
16,000 frames each way per build, none lost. Not tested yet: sending while
another node loads the bus, and long runs.

It is on in the normal firmware. For a BA2 that can never send, build with
`BA2_ENABLE_CAN_TX=0` (`main.h`).

## Use on Linux

Open the channel with `listen-only off`:

```bash
sudo ip link set can0 down
sudo ip link set can0 type can bitrate 1000000 sample-point 0.875 sjw 10 \
     fd off listen-only off
sudo ip link set can0 up
cansend can0 123#11223344
```

For CAN FD 1M/2M use `... sjw 10 dbitrate 2000000 dsample-point 0.8 dsjw 4 fd on
listen-only off`, and `cansend can0 123##1112233` (`##1` = with rate switch).

- `can0` is J4, `can1` is J5. Each is opened on its own, so one can send while
  the other only listens.
- With `listen-only on` a channel stays silent, as before: it sends nothing and
  acknowledges nothing.
- Firmware built with `BA2_ENABLE_CAN_TX=0` ignores a channel opened with
  `listen-only off`: Linux shows it as up, but it neither sends nor receives.
- A channel opened with `listen-only off` acknowledges the frames of all other
  nodes. **All bit rates must be right**, or it disturbs the bus.

## What to expect

- Linux gets its frame back (candump shows it) only when another node has
  acknowledged it. Alone on the bus, BA2 repeats the frame until someone does.
- Frames of one channel go out in the order in which the PC sent them, not by
  priority of their ID.
- Sent and received frames reach the PC in the order of the bus.
- After 32 failed attempts in a row the CAN controller leaves the bus (bus-off).
  BA2 joins again after 100 ms and continues with the same frame. So frames can
  come late after a bus fault. Close the channel to drop them.
- Two nodes must not send different frames with the same ID at the same time.
  They collide again and again until one goes bus-off. This also holds for J4
  and J5 on one bus.
- Trigger recordings and SD logs contain the sent frames too. A trigger on an ID
  also reacts to a sent frame.

The console prints one line per channel and second:

```
CANTX J4 sent=1200 waiting=0 rejected=0 busOff=0
```

`rejected` counts frames that can't be sent, for example CAN FD on a channel
opened as classic.

## Limits

- Bus-off and bus errors on the PC: see [HEALTH.md](HEALTH.md).
- No loop back and no one-shot mode.
- The time at which a frame leaves is decided by the PC. For
  exact times play a file: [BLF_PLAYBACK.md](BLF_PLAYBACK.md).
- Windows is not covered yet (F14).
- The firmware asks for 500 mA from USB instead of 100 mA when it can send,
  because the transceiver of J5 needs 150 to 200 mA. The current has not been
  measured.

## Tests

- `tests/can_tx/run.sh`: the firmware sources against a simulated bus, CAN
  controller, USB and Linux driver. Runs on any PC with g++.
- `HIL_PROFILE=can_tx` in Jenkins: on the board, see [hil/README.md](../hil/README.md).
