# Hardware-in-the-loop tests (HIL)

The Jenkins job `BusAnalizerII-build` can flash the firmware it just built into
a real BusAnalizerII board, record the board's console and pass or fail the
build on what the console says. Everything here also runs by hand.

## Rig (ghita-desktop)

| Item | Connection | Name on the host |
| --- | --- | --- |
| BusAnalizerII Rev B board | SWD to J-Link EDU | probe serial `269304348`, `/opt/SEGGER/JLink_V838/bin` |
| BA2 console, USART1 on SV1, 115200 | FTDI FT232R A50285BI | `/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A50285BI-if00-port0` |
| BA1 `generator_CAN` ([BusAnalizer repo](https://github.com/bogdan-tirzioru/BusAnalizer/tree/master/generator_CAN)), USART1, 115200 | CH340, no serial, hub port 7.4 | `/dev/serial/by-path/pci-0000:02:00.0-usb-0:7.4:1.0-port0` (keep it on that port) |
| generator CAN bus | to BA2 J4 (CAN2, FDCAN3), 120 Ω terminated | |
| BA2 USB HS (USB3300) | USB cable | `/dev/hil-ba2-usb` (only with `BA2_ENABLE_USB=1`, not tested yet) |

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

## Running from Jenkins

Build with parameters, tick `RUN_HIL`, pick a profile:

| Profile | Checks | Firmware needs |
| --- | --- | --- |
| `boot` | banner, CPU clock, board ID, main-loop `CAN rx=` heartbeat, no `FAIL`/fault text | anything |
| `hyperram` (default) | `boot` + HyperRAM memory, config register and burst stress tests, 0 byte errors | `BA2_ENABLE_HYPERRAM=1` (master default) |
| `can` | `boot` + at least 1000 frames received, 0 drop/FIFO lost/errors | `BA2_ENABLE_CAN=1`, generator wired to J4, `HIL_CANGEN_CMDS` set |
| `can_iso` | `can` + at least 1000 frames on J5 (`CANCH j5rx=`), 0 J5 errors/FIFO lost | `BA2_ENABLE_CAN_ISO=1`, generator wired to J5, `HIL_CANGEN_CMDS` set |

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

The generator gets `can status` added at the end, and `0` (pause) after the
capture. Results are archived under `hil-out/`:

- `console.log`: console with time stamps from the start of capture
  (`console.log.raw` is the exact bytes)
- `hil-summary.txt`: each rule with PASS/FAIL and the line it matched
- `jlink-flash.log`, `cangen.log`, `hil-run.txt` (image hash, ports, time)

The stage only runs when `RUN_HIL` is ticked, so normal builds are unchanged.

## Running by hand

```bash
HIL_PROFILE=hyperram HIL_SECONDS=30 hil/run_hil.sh firmBoard735/Debug/firmBoard735.elf /tmp/hil
```

Close minicom/screen on the console port first; the preflight refuses a port
that another program holds open. If `scripts/jlink-remote.sh` has a GDB server
running on the probe, stop it or set `STOP_GDB_SERVER=1`.

## Lock

`run_hil.sh` takes an `flock` on `/tmp/busanalizer-hil.lock` for the whole run
(preflight to verdict), so a manual run and a Jenkins run wait for each other.
The Jenkinsfile also has `disableConcurrentBuilds()`.

## Adding checks

Rules live in `hil/expect/<profile>.rules`; see the top of `check_log.py` for
the syntax (`require`, `forbid`, `order`, `min_last`, `max_last`, `max_all`,
`include`, `stop`). A new profile needs only a new `.rules` file and its name
added to `HIL_PROFILE` in the Jenkinsfile.
