# HyperRAM buffers

The 16 MiB HyperRAM (IC3) is split into three parts that work side by side.
They exist in the default firmware (`BA2_USB_CLASS_GS_USB`). The CDC firmware
uses the HyperRAM for its capture check instead.

| Part | Size | Holds at full load (FD 1M/5M, J4 and J5) | Used for |
| --- | --- | --- | --- |
| USB buffer | 6 MiB, 87,808 frames | about 6 s | frames that the PC doesn't take in time |
| Trigger recording | 6 MiB, 87,808 frames | about 6 s | the time before and after a bus error or a chosen ID |
| SD card buffer | 3.9 MiB, 57,344 frames | about 4 s | the slow moments of a microSD card, or 51,600 frames of a [playback](BLF_PLAYBACK.md) |

Time markers and bus errors are stored as records too, so a little less fits.
`BA2_HYPERRAM_BUFFERS=0` in `main.h` switches all three off.

## USB buffer

Nothing to set. Frames normally go from the internal queue straight to USB.
When 2,048 of them wait, new ones go through the HyperRAM until the PC has caught up.
This covers pauses of the PC. It does not raise the highest frame rate, which
the CPU limits.

## Trigger recording

BA2 records all CAN traffic all the time, also while SavvyCAN or candump use
can0 and can1. After power-up the trigger is armed for bus errors and records
2 s after the first one. The recording then stays until the trigger is armed
again. Choosing another trigger while it waits keeps what is recorded so far.
CAN must be running (`ip link set can0 up ...`).

One-time setup on the PC, so that no sudo is needed (your user must be in the
group `plugdev`):

```
sudo cp hil/udev/99-busanalizer-usb.rules /etc/udev/rules.d/
sudo udevadm control --reload && sudo udevadm trigger --subsystem-match=usb
```

Use:

```
tools/ba2_capture.py status
tools/ba2_capture.py arm --bus-error
tools/ba2_capture.py arm --id 1A3 --after 1000
tools/ba2_capture.py read error.log --wait 60
```

`read` writes a log like `candump -L`, which SavvyCAN and `canplayer` open, and
`error.log.events.txt` with the trigger and all bus errors. Times are seconds
since BA2 was switched on, to 1 us, taken by the CAN controller. All options:
`tools/ba2_capture.py --help`.

## microSD logging without a PC

**Not tested on hardware yet:** the card slot is not populated on Rev B board
#1 (2026-12-23). Only the buffer in front of the card was tested, on a PC with
a simulated card. Without a card BA2 works as usual.

With a FAT32 card in the board and no PC for 5 s (a USB charger is enough),
BA2 opens both CAN channels by itself at 1M/5M (`BA2_CAN_NOMINAL_BITRATE`,
`BA2_CAN_DATA_BITRATE`) and writes `LOG00001.BA2`, `LOG00002.BA2` and so on.
A PC that connects ends the logging. The file is saved every second, so
pulling the power loses about the last second. On the PC:

```
tools/ba2_capture.py convert LOG00001.BA2 drive.log
```

At full load the logs grow by about 1 MB/s. A new file starts at 1 GiB.

## HyperRAM speed

The HyperRAM runs slowly on purpose, because its fast edges disturbed CAN
reception ([HW-016](HW_ISSUES.md)). It still copies about 13 MB/s; both CAN
channels at full load need about 1 MB/s per part. After changing one of the
`BA2_HYPERRAM_*` settings in `main.h`, run the profiles `hyperram_full` and
`usb_buffer`.

A small risk stays on J4 at full load while a lot is read back: about one lost
frame per 90 MB read. A 3 s pause of the PC is about 3 MB.

## Checking it

Each block has a checksum. A damaged block is dropped and its frames are reported
as lost, see [HEALTH.md](HEALTH.md). The part for the SD card has none.

The console prints one line per second:

```
HRBUF usb=0 usbMax=0 spilled=0 usbLost=0 trig=armed rec=87808 trigLost=0 sd=idle ...
```

`usbLost`, `trigLost`, `sdLost` and `dmaErr` must stay 0. `usbMax` is the most
frames that waited in the HyperRAM since power-up.

| Test | How |
| --- | --- |
| Buffer logic and the PC tool, no board | `tests/can_buffers/run.sh`, `tests/test_ba2_capture.py` |
| USB buffer, trigger, SD card on the rig | profiles `usb_buffer`, `trigger`, `sd_log` in [hil/README.md](../hil/README.md) |
