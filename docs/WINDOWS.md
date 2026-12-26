# BA2 on Windows (F14)

State: 2026-12-26. Passed on Windows 11 with the board: `station.py` (sending and
receiving at all four bit rates, signals by name, the smoke suite) and the suites
`load` and `bitrates`, no frame lost; trigger recordings, also beside a CAN program.
Python needed at most 17% of one processor core in the suites. The Jenkins job
`BA2-station` passed on Windows and on Linux.

## Use it

1. Flash firmware that has the USB description for Windows (`usbd_gs_winusb.c`).
   On Linux, `lsusb -d 1209:2323 -v` then shows `bcdDevice 2.01`.
2. Plug BA2 into a Windows 10 or 11 PC. Windows loads its own WinUSB driver, so
   there is nothing to install and no administrator is needed. Device Manager
   shows two entries under *Universal Serial Bus devices*: CAN, and the trigger
   recordings.
3. Install Python 3.11 or newer from python.org, then in the folder of the
   repository:

   ```
   py -m venv venv
   venv\Scripts\pip install ./python pytest pyserial
   venv\Scripts\ba2 devices
   ```

   The last command shows the serial number of BA2.
4. The whole test, with J4, J5 and the CAN generator on one bus:

   ```
   venv\Scripts\python hil\station.py
   ```

   Without the generator add `--no-generator`.

| Tool | On Windows |
| --- | --- |
| `ba2` package and command | yes, see [python/README.md](../python/README.md) |
| `tools/ba2_capture.py`, trigger recordings | yes, also while a CAN program runs |
| `hil/station.py`, `hil/can_suite.py` | yes |
| Flashing with the J-Link, firmware build, BA2 console checks (`run_hil.sh`) | no, on the Linux PC |

**CAN generator (BA1):** its USB port works on Windows only with firmware that has
`usbd_cdc_windows.c`. Older firmware shows a COM port with code 10.

If Windows shows an unknown device or a warning sign: in Device Manager, uninstall
the device and plug it in again. It may still remember firmware without the
description. A driver installed by hand, for example with Zadig, has to be removed
too, because Windows prefers it. `pnputil /enum-devices /connected /drivers` shows
its name, such as `oem163.inf`. Then, as administrator:

```
pnputil /delete-driver oem163.inf /uninstall
```

## Jenkins

`Jenkinsfile.station` runs `hil/station.py` on the PC that has BA2, with the same
steps on Windows and Linux.

1. **Node.** On the Jenkins server: *Manage Jenkins > Nodes > New Node*, label
   `ba2-windows`, *Usage: Only build jobs with label expressions matching this
   node*. The usage matters: otherwise the firmware build may start on Windows.
   Then start the agent on the Windows PC with the command that Jenkins shows. It
   needs Java, Git and Python (with the `py` launcher).
2. **Job.** *New Item > Pipeline*, *Pipeline script from SCM*, this repository,
   script path `Jenkinsfile.station`.
3. **Run.** The parameter `STATION` chooses the PC: `ba2-windows`, or `built-in`
   for the Jenkins PC itself.

It tests the firmware that is already on the board.

## How it works

- BA2 answers Windows with *Microsoft OS 2.0 descriptors* that ask for WinUSB, one
  entry per USB interface. Other systems ignore them. Linux still uses `gs_usb`.
- Each interface has a GUID by which programs find it. The one for CAN is that of
  candleLight, which `python-can-gs-usb-fd` looks for.
- `hil/test_winusb_desc.py` checks the descriptors in the source,
  `hil/winusb_desc.py` those of a connected board.
- When they change, raise `GS_USB_BCD_DEVICE`: Windows remembers what it read.
