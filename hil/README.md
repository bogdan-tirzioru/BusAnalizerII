# Hardware-in-the-loop tests (HIL)

The Jenkins job `BusAnalizerII-build` can flash the firmware it just built into
a real BusAnalizerII board, record the board's console and pass or fail the
build on what the console says. Everything here also runs by hand.

## Rig (ghita-desktop)

| Item | Connection | Name on the host |
| --- | --- | --- |
| BusAnalizerII Rev B board | SWD to J-Link EDU | any probe: found by the board's chip UID `002B0007-31395113-39393533`; `/opt/SEGGER/JLink_V838/bin` |
| BA2 console, USART1 on SV1, 115200 | FTDI FT232R A50285BI | `/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A50285BI-if00-port0` |
| BA1 `generator_CAN` ([BusAnalizer repo](https://github.com/bogdan-tirzioru/BusAnalizer/tree/master/generator_CAN)), USART1, 115200 | CH340 (1a86:7523), no serial | any port: found as the only CH340 connected |
| generator CAN bus | to BA2 J4 (CAN2, FDCAN3) and J5 (CAN1, FDCAN1, isolated), one bus, terminated | |
| BA2 USB HS (USB3300) | USB-C J1 (also the board's only supply) | `ttyACM*`, VID:PID 0483:5740, found by `usb_cdc_check.py` |

USB ports and J-Links can be swapped freely. `hil/find_rig.py` finds both at the
start of a run:

- **CAN generator:** the only CH340 connected. With two, the run stops and lists
  them; unplug one or set `HIL_CANGEN_PORT`.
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
| `hyperram` (default) | `boot` + HyperRAM memory, config register and burst stress tests, 0 byte errors | `BA2_ENABLE_HYPERRAM=1` (master default) |
| `can` | `boot` + at least 1000 frames received, 0 drop/FIFO lost/errors | `BA2_ENABLE_CAN=1`, generator wired to J4, `HIL_CANGEN_CMDS` set |
| `can_iso` | `can` + at least 1000 frames on J5 (`CANCH j5rx=`), 0 J5 errors/FIFO lost | `BA2_ENABLE_CAN_ISO=1`, generator wired to J5, `HIL_CANGEN_CMDS` set |
| `usb` | `boot` lines + USB HS init, `speed=HS`, then a host-side CDC echo after the capture | `BA2_ENABLE_USB=1`, J1 cabled to the rig PC |
| `combined` | `usb` + `can_iso`, with the CDC echo (`HIL_USB_SECONDS`, default 15) running during the CAN capture | all of the above with `BA2_USB_CLASS=BA2_USB_CLASS_CDC` |
| `socketcan` | USB HS gs_usb: Linux brings the BA2 interfaces up listen-only (`HIL_CAN_BITRATE`/`HIL_CAN_DBITRATE`, default 1M/2M) and `hil/socketcan_check.py` counts the generator frames on J4 and J5 for `HIL_USB_SECONDS`: at least 1000 each, no counter gaps, no kernel RX drops; console shows both channels started and no drops/FIFO lost. `HIL_CAN_CHANNELS=j4` or `j5` opens only that channel and checks that the other stays stopped, to see the CPU load of one channel | `BA2_USB_CLASS=BA2_USB_CLASS_GS_USB` (default), `BA2_ENABLE_CAN_ISO=1`, J1 cabled, generator running, one-time setup below |

The `can` and `can_iso` profiles also need the board's HyperRAM capture
sequence check (`HYPERRAM CAPTURE VERIFY: PASS`), which prints after 100,000
frames. At 50% generator load that takes about 25 s on two channels and 50 s
on one, so set `HIL_SECONDS` to 60 or more; the capture stops as soon as the
check has printed. With `BA2_ENABLE_CAN_ISO=1` the `CANCH` line also shows
`j5busErr`/`j4busErr`, the CAN protocol errors logged by each FDCAN (ECR.CEL).

`HIL_CANGEN_CMDS` example for the `can` profile (one command per line,
the same text you would type in the generator terminal):

```
can fd 1m 2m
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
- `usb-cdc.txt` (`usb` and `combined` profiles): host-side echo result

The stage only runs when `RUN_HIL` is ticked, so normal builds are unchanged.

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
`include`, `stop`). A new profile needs only a new `.rules` file and its name
added to `HIL_PROFILE` in the Jenkinsfile.
