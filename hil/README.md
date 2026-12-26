# Hardware-in-the-loop tests (HIL)

The Jenkins job `BusAnalizerII-build` can flash the firmware it just built into
a real BusAnalizerII board, record the board's console and pass or fail the
build on what the console says. Everything here also runs by hand.

## Rig (ghita-desktop)

| Item | Connection | Name on the host |
| --- | --- | --- |
| BusAnalizerII Rev B board | SWD to J-Link EDU | any probe: found by the board's chip UID `002B0007-31395113-39393533`; `/opt/SEGGER/JLink_V838/bin` |
| BA2 console, USART1 on SV1, 115200 | FTDI FT232R A50285BI | `/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A50285BI-if00-port0` |
| BA1 `generator_CAN` ([BusAnalizer repo](https://github.com/bogdan-tirzioru/BusAnalizer/tree/master/generator_CAN)) | its own USB port (also its supply), or USART1 at 115200 through a CH340 (1a86:7523) | any port: found by the USB name `BusAnalizer CAN generator`, else as the only CH340 connected |
| generator CAN bus | to BA2 J4 (CAN2, FDCAN3) and J5 (CAN1, FDCAN1, isolated), one bus, terminated | |
| BA2 USB HS (USB3300) | USB-C J1 (also the board's only supply) | `ttyACM*`, VID:PID 0483:5740, found by `usb_cdc_check.py` |

USB ports and J-Links can be swapped freely. `hil/find_rig.py` finds both at the
start of a run:

- **CAN generator:** its own USB port. Firmware from before 2026-12-22 has none;
  then it is the only CH340 connected. With two, the run stops and lists them;
  unplug one or set `HIL_CANGEN_PORT`.
- **J-Link:** every connected probe attaches to its target and reads the chip ID
  and unique ID, without writing or resetting. The probe on the board with
  `HIL_BOARD_UID` is used. A probe named in `JLINK_SERIAL` gets the same check,
  so the generator board (STM32H750) is never flashed by mistake. For another
  BusAnalizerII board set `HIL_BOARD_UID` to its UID from
  `firmBoard735/Core/Src/board_id.c`, or to `any`.

The console adapter is still named by its serial number (`HIL_CONSOLE_PORT`).

## One-time setup

1. **Serial names.** Plug in both USB-UARTs and run `hil/udev/list-serial.sh`.
   Copy each adapter's `ID_VENDOR_ID`, `ID_MODEL_ID` and `ID_SERIAL_SHORT`
   into `hil/udev/99-busanalizer-hil.rules` (the `REPLACE_*` fields), then:

   ```bash
   sudo cp hil/udev/99-busanalizer-hil.rules /etc/udev/rules.d/
   sudo udevadm control --reload && sudo udevadm trigger
   ls -l /dev/hil-*
   ```

   Adapters without a unique serial: match on `ID_PATH` (the USB port)
   instead, as the comment in the rules file shows.
2. **Permissions.** `sudo usermod -aG dialout jenkins` then
   `sudo systemctl restart jenkins`. J-Link needs SEGGER's udev rule (installed
   by the SEGGER package) or the last line of the rules file.
3. **J-Link Commander.** `flash_jlink.sh` uses `JLinkExe` from `PATH`, then
   `/opt/SEGGER/JLink`, then the copy inside the CubeIDE 1.11 plugin folder.
   Jenkins runs as user `jenkins`, which does not see `~ghita/.eclipse`, so
   install the SEGGER J-Link package or set `JLINK_EXE` in the job.
4. **Python 3** only, no extra packages (the serial code uses `termios`).

5. **SocketCAN profile only.** The kernel's `gs_usb` driver must load
   (`sudo modprobe gs_usb`; Ubuntu loads it on hotplug) and the `jenkins`
   user needs to run `ip link set` as root without a password. Add
   `/etc/sudoers.d/busanalizer-hil` (with `sudo visudo -f`):

   ```
   jenkins ALL=(root) NOPASSWD: /usr/sbin/ip link set dev can0 down, /usr/sbin/ip link set dev can0 up, /usr/sbin/ip link set dev can0 type can *
   jenkins ALL=(root) NOPASSWD: /usr/bin/ip link set dev can0 down, /usr/bin/ip link set dev can0 up, /usr/bin/ip link set dev can0 type can *
   jenkins ALL=(root) NOPASSWD: /usr/sbin/ip link set dev can1 down, /usr/sbin/ip link set dev can1 up, /usr/sbin/ip link set dev can1 type can *
   jenkins ALL=(root) NOPASSWD: /usr/bin/ip link set dev can1 down, /usr/bin/ip link set dev can1 up, /usr/bin/ip link set dev can1 type can *
   ```

   Ubuntu on the rig uses sudo-rs, which refuses wildcards inside command
   arguments (`dev can*`), so each interface name is listed. With BA1's
   gs_usb firmware plugged in too, BA2 may become can2/can3: add those.

   `socketcan_check.py` calls `sudo -n ip link set dev canN ...`; set
   `HIL_IP_CMD` to change that. The test reads frames itself (Python raw CAN
   sockets), so `can-utils` is not needed.

## Running from Jenkins

Build with parameters, tick `RUN_HIL`, pick a profile:

| Profile | Checks | Firmware needs |
| --- | --- | --- |
| `boot` | banner, CPU clock, board ID, main-loop `CAN rx=` heartbeat, no `FAIL`/fault text | anything |
| `hyperram` (default) | `boot` + HyperRAM memory, config register, burst stress and size tests (both dies, all address bits, die boundary), 0 byte errors | `BA2_ENABLE_HYPERRAM=1` (master default) |
| `hyperram_full` | `hyperram` + four patterns written to and read from all 16 MiB, one after a 10 s hold | `BA2_HYPERRAM_FULL_TEST=<passes>`; Jenkins adds `=1` when `FIRMWARE_DEFINES` does not set it. Set `HIL_SECONDS` to 120 per pass |
| `can` | `boot` + at least 1000 frames received, 0 drop/FIFO lost/errors | `BA2_ENABLE_CAN=1`, generator wired to J4, `HIL_CANGEN_CMDS` set |
| `can_iso` | `can` + at least 1000 frames on J5 (`CANCH j5rx=`), 0 J5 errors/FIFO lost | `BA2_ENABLE_CAN_ISO=1`, generator wired to J5, `HIL_CANGEN_CMDS` set |
| `usb` | `boot` lines + USB HS init, `speed=HS`, then a host-side CDC echo after the capture | `BA2_ENABLE_USB=1`, J1 cabled to the rig PC |
| `combined` | `usb` + `can_iso`, with the CDC echo (`HIL_USB_SECONDS`, default 15) running during the CAN capture | all of the above with `BA2_USB_CLASS=BA2_USB_CLASS_CDC` |
| `socketcan` | USB HS gs_usb: Linux brings the BA2 interfaces up listen-only (`HIL_CAN_BITRATE`/`HIL_CAN_DBITRATE`, default 1M/5M) and `hil/socketcan_check.py` counts the generator frames on J4 and J5 for `HIL_USB_SECONDS`: at least 1000 each, no counter gaps, no kernel RX drops; console shows both channels started and no drops/FIFO lost | `BA2_USB_CLASS=BA2_USB_CLASS_GS_USB` (default), `BA2_ENABLE_CAN_ISO=1`, J1 cabled, generator running, one-time setup below |
| `can_suite` | Many CAN scenarios after one flash: `hil/can_suite.py` runs the list `HIL_CAN_SUITE` and checks every frame on J4 and J5 (or only `HIL_CAN_CHANNELS`), see [CAN suites](#can-suites) | as `socketcan`, plus generator firmware with the scenario commands |
| `can_tx` | BA2 sends: J4 to J5, J5 to J4 and both at once, at classic 1M, FD 1M/2M, classic 500k and FD 1M/5M. `hil/can_tx_check.py` checks every frame on the other channel, its confirmation in Linux and the order; under a minute after flashing. The generator only acknowledges | `BA2_ENABLE_CAN_TX=1`, which Jenkins adds when `FIRMWARE_DEFINES` does not set it. `HIL_CANGEN_CMDS` and `HIL_SECONDS` are not used |

`FIRMWARE_DEFINES` changes firmware switches for one build without a commit:
one `NAME=VALUE` per line, for example `BA2_USB_CLASS=BA2_USB_CLASS_CDC`. The
job writes them to `Core/Inc/ba2_build_config.h`, which `main.h` includes when
it exists.

The `can` and `can_iso` profiles also need the board's HyperRAM capture
sequence check (`HYPERRAM CAPTURE VERIFY: PASS`), which prints after 100,000
frames. At 50% generator load that takes about 25 s on two channels and 50 s
on one, so set `HIL_SECONDS` to 60 or more; the capture stops as soon as the
check has printed. With `BA2_ENABLE_CAN_ISO=1` the `CANCH` line also shows
`j5busErr`/`j4busErr`, the CAN protocol errors logged by each FDCAN (ECR.CEL).

`HIL_CANGEN_CMDS` example for the `can` profile (one command per line,
the same text you would type in the generator terminal):

```
can fd 1m 5m
50
```

Before the commands the generator gets a bare CR, which clears any stray
bytes in its line buffer, and `can status` is added at the end. The run fails
right away, before flashing, when the generator answers `Unknown command`,
`CAN command failed` or `Command too long`, prints no `CAN STATUS` line (not
responding: replug the CH340), or reports a mode or bit rate other than the
last `can ...` command asked for (`hil/check_cangen.py`, result in
`cangen-check.txt`). After the capture the generator gets `0` (pause). Results are archived under `hil-out/`:

- `console.log`: console with time stamps from the start of capture
  (`console.log.raw` is the exact bytes)
- `hil-summary.txt`: each rule with PASS/FAIL and the line it matched
- `jlink-flash.log`, `cangen.log`, `hil-run.txt` (image hash, ports, time)
- `can-suite.txt` (`can_suite` profile): result of each scenario
- `can-tx.txt` (`can_tx` profile): result of each direction and bit rate
- `usb-cdc.txt` (`usb` and `combined` profiles): host-side echo result

The stage only runs when `RUN_HIL` is ticked, so normal builds are unchanged.

## CAN suites

`HIL_PROFILE=can_suite` takes a list of scenarios from `hil/suites/`. For each
one the generator is stopped and set up, Linux opens J4 and J5 at the same bit
rates, and then the generator sends an exact number of frames from frame 0.
Each channel must deliver all of them with the right ID, type, length, payload
and order. `HIL_CANGEN_CMDS` and `HIL_SECONDS` are not used.

| Suite | What it covers | Time |
| --- | --- | --- |
| `smoke` | one short run of each kind of traffic | 1 min |
| `full` | all suites below except `error_moments`, `limits` and `soak` | 17 min |
| `formats` | all lengths, frame types, 11 and 29-bit IDs, payload patterns at 1M/5M | 1 min |
| `bitrates` | all 20 bit rate combinations at full load, longest frames | 2 min |
| `bit_patterns` | payloads and IDs with many stuff bits or edges, 29-bit ID boundaries | 2 min |
| `rates_lengths` | every length at every bit rate, FD without rate switch, each FD length back to back | 2 min |
| `load` | load from 5 to 90%, bursts of 2 to 2000 frames, uneven pauses below 10 ms | 2 min |
| `networks` | bit rates, IDs and lengths as on CANopen, J1939, diagnostics and car networks | 1 min |
| `quiet_bus` | pauses from 1 ms to 1 s between frames, fixed and random | 3 min |
| `reconfig` | bit rate and mode changes, one channel alone, wrong receiver settings and recovery | 1 min |
| `remote` | remote frames alone and mixed with data frames | 1 min |
| `id_esi` | 11 and 29-bit IDs in turn, CAN FD frames marked error passive (ESI) | 1 min |
| `bus_errors` | frames destroyed on purpose; BA2 must still deliver each frame exactly once | 1 min |
| `error_moments` | the same errors at other moments within a bit; mostly fails on Rev B #1 (HW-018), and one pass proves nothing | 2 min |
| `limits` | short frames at the highest rate; fails with short FD frames at full load: BA2 passes about 14,850 frames/s per channel to the PC | 2 min |
| `soak` | long runs, over a million frames | 13 min |

Each scenario ends as:

- `PASS`: every frame arrived, correct and in order.
- `FAIL`: anything else. The build turns red.
- `KNOWN`: the only thing wrong is a hardware fault that is on record. The build
  turns yellow (unstable), not green. No fault is on record now, so this doesn't
  occur. `KNOWN_FAULT` in `can_suite.py` turns it on for frames lost after a
  quiet bus. It was used until C43 was removed from Rev B #1 (HW-017): a board
  with C43 fitted fails `quiet_bus`.
  A channel that receives nothing at all is always a `FAIL`.

A scenario also fails when the generator goes bus-off or counts many bus errors
that the scenario didn't ask for, even if the repeated frames all arrived.

Not covered, because the hardware or firmware can't do it:

| CAN case | Why |
| --- | --- |
| BA2 sending and acknowledging | not in the suites, see the `can_tx` profile. Sending while the generator sends too is not covered yet |
| Error frames shown in Linux | checked by hand on 2026-12-26, see [HEALTH.md](../docs/HEALTH.md) |
| Short circuits, broken wires, wrong termination | needs a fixture on the bus |
| Exact time stamps | checked by `ba2 check`, see [FRAME_TIMES.md](../docs/FRAME_TIMES.md) |
| Bit timing tolerance, sample point limits, data rates other than 1, 2, 4, 5M | the generator's bit timings are fixed |

A scenario is a name and generator commands, so a new test needs no code:

```
[pause 20 ms]
can fd 1m 5m
gap 20ms
count 500
```

The first command must be `can ...` and `count` is required. The commands are
explained in the generator's `USAGE.md`. Lines with `@` are for the test itself:
`@channels j5` limits a scenario to one channel, `@listen j5 can fd 1m 2m` opens
a channel with other settings than the bus has, `@expect j5 none` says it must
then receive nothing, and `@include formats` takes over another suite. For a new suite, also add its name to `HIL_CAN_SUITE` in the
Jenkinsfile.

Without flashing, on a board that is already running (needs `ip link` rights):

```bash
python3 hil/can_suite.py quiet_bus --ip "sudo ip"          # both channels
python3 hil/can_suite.py quiet_bus --ip "sudo ip" --only random --channels j4
python3 hil/can_suite.py quiet_bus --list                  # only show it
```

A failing channel reports how many frames are missing, wrong or repeated. When
the other channel received them, it also prints how long the bus had been quiet
before the lost frames. `generator or bus fault` means the generator's own
second CAN port saw a problem too, so BA2 is not to blame.

`hil/can_plan.py` predicts the generator's frames and must match its
`traffic.c`. `python3 hil/test_can_plan.py [<test_traffic binary>]` checks this
and the suite runner on any PC.

## HyperRAM buffer tests

What they test is in [docs/HYPERRAM_BUFFERS.md](../docs/HYPERRAM_BUFFERS.md).

| Profile | `FIRMWARE_DEFINES` | Other settings | Checks |
| --- | --- | --- | --- |
| `usb_buffer` | `BA2_TEST_USB_STALL_MS=3000` | `HIL_CANGEN_CMDS` = `can fd 1m 5m`, `100`; `HIL_USB_SECONDS` 25 or more, `HIL_SECONDS` 10 more | USB stops for 3 s in every 10 s; Linux must still get every frame |
| `trigger` | none | none, the test sets up the generator | records around a bus error, an ID and a request from the PC, every frame and time stamp |
| `sd_log` | `BA2_SD_LOG_WITH_USB=1` | as `usb_buffer`; a FAT32 card in the board | SD card writing at full load without loss, USB beside it without loss |

`trigger` reads the recording over USB, which needs a second udev rule once:

```
sudo cp hil/udev/99-busanalizer-usb.rules /etc/udev/rules.d/
sudo udevadm control --reload && sudo udevadm trigger --subsystem-match=usb
```

## Running by hand

```bash
HIL_PROFILE=hyperram HIL_SECONDS=30 hil/run_hil.sh firmBoard735/Debug/firmBoard735.elf /tmp/hil
```

Close minicom/screen on the console port first; the preflight refuses a port
that another program holds open. If `scripts/jlink-remote.sh` has a GDB server
running on the probe, stop it or set `STOP_GDB_SERVER=1`.

## J-Link leftovers

JLinkExe leaves an orphaned copy of itself after each run. `flash_jlink.sh`
stops its own copy when it exits and, before flashing, any orphaned copy left
by earlier runs of the same user.

## Lock

`run_hil.sh` takes an `flock` on `/tmp/busanalizer-hil.lock` for the whole run
(preflight to verdict), so a manual run and a Jenkins run wait for each other.
The file is opened read-only, so a lock file created by `jenkins` also works
for a run by hand.
The Jenkinsfile also has `disableConcurrentBuilds()`.

## Adding checks

Rules live in `hil/expect/<profile>.rules`; see the top of `check_log.py` for
the syntax (`require`, `forbid`, `order`, `min_last`, `max_last`, `max_all`,
`start`, `include`, `stop`). A new profile needs only a new `.rules` file and its name
added to `HIL_PROFILE` in the Jenkinsfile.

## The same test on Windows and Linux

`hil/station.py` tests the BA2 that is connected to a PC, on either system: it is
found, sends at all bit rates, plays BLF files from its RAM (`playback_check.py`),
handles signals by name, and receives the frames of the generator (`can_suite.py`). It doesn't flash. `Jenkinsfile.station` runs it as
a Jenkins job. It prints BA2's firmware version, and fails when BA2's own error log
has a new line after a part or BA2 has restarted. Setup: [docs/WINDOWS.md](../docs/WINDOWS.md).

`python3 hil/winusb_desc.py` (with pyusb) reads the USB description for Windows
from a connected BA2 and checks it, also under Linux.
