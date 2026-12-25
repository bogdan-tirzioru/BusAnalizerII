# Viewing BA2 traffic in SavvyCAN

[SavvyCAN](https://github.com/collin80/SavvyCAN) is a graphical CAN viewer. BA2
needs no plugin for it: Linux shows the board as two SocketCAN interfaces, and
SavvyCAN opens those.

| Interface | BA2 connector |
| --- | --- |
| `can0` | J4 (not isolated) |
| `can1` | J5 (isolated) |

With another CAN adapter plugged in, the numbers can differ. `ip -br link` lists
the interfaces.

BA2 only receives. The windows under **Send Frames** (playback, custom sender,
fuzzing, UDS and OBD-II) can't reach the bus through it. Firmware built with
`BA2_ENABLE_CAN_TX=1` can send, see [CAN_SENDING.md](CAN_SENDING.md); not tried
with SavvyCAN yet.

*The steps follow SavvyCAN V243_2. Its windows and its candump import were
checked in a build of that version without a board; live capture from BA2 in
SavvyCAN has not been tried yet.*

## Install (once)

1. Download the Linux file ending in `x86_64.AppImage` from the
   [V243_2 release](https://github.com/collin80/SavvyCAN/releases/tag/V243_2).
2. Make it executable and start it:

   ```bash
   chmod +x SavvyCAN-*x86_64.AppImage
   ./SavvyCAN-*x86_64.AppImage
   ```

   If it complains about FUSE, add `--appimage-extract-and-run` at the end.

Start SavvyCAN as your normal user, **not with `sudo`**. With root rights it may
overwrite the bit timing set in step 1 below.

## 1. Open the CAN interfaces

Plug BA2 into USB-C J1. SavvyCAN can't set the bit rate of a SocketCAN
interface, so set it in a terminal first. It must match the bus. For CAN FD at
1M/5M (the BA2 default):

```bash
for i in can0 can1; do
  sudo ip link set $i down
  sudo ip link set $i up type can bitrate 1000000 sample-point 0.875 sjw 10 \
      dbitrate 5000000 dsample-point 0.813 dsjw 3 fd on listen-only on
done
```

For another bus, replace everything after `type can`:

| Bus | Settings |
| --- | --- |
| FD 1M/2M | `bitrate 1000000 sample-point 0.875 sjw 10 dbitrate 2000000 dsample-point 0.8 dsjw 4 fd on listen-only on` |
| FD 500k/2M | `bitrate 500000 sample-point 0.875 sjw 20 dbitrate 2000000 dsample-point 0.8 dsjw 4 fd on listen-only on` |
| Classic 500k | `bitrate 500000 sample-point 0.875 sjw 20 fd off listen-only on` |

Keep the sample points: without them Linux picks its own, which gave bus errors.
Repeat this step after replugging or resetting the board.

Check that frames arrive before you start SavvyCAN (`sudo apt install can-utils`
if `candump` is missing):

```bash
candump -n 5 can0
```

## 2. Connect SavvyCAN

1. Choose **Connection > Open Connection Window**, then **Add New Device
   Connection**.
2. Click **Manual setup** and select **QT SerialBus Devices (SocketCAN, PeakCAN,
   etc)**.
3. Set **SerialBus Device Type** to `socketcan` and **Port** to `can0`.
4. On a CAN FD bus, tick **CAN-FD**. It is off by default, and without it
   SavvyCAN says it is connected but shows no FD frames.
5. Click **Create New Connection**.
6. For J5 as well, repeat with `can1`.

![New Connection window with the settings for can0](images/savvycan-new-connection.png)

Don't double-click `can0` in **Detected devices** on an FD bus: that connects at
once, with CAN-FD off. To repair such a connection, select it, tick **Enable CAN
FD** and click **Save Bus Settings**. SavvyCAN then also uses CAN FD for new
connections, so later a double-click is enough.

The two speed fields have no effect here; the `ip link` settings count.

The **Bus** column numbers the connections in the order of the list, so add
`can0` first to get J4 as bus 0 and J5 as bus 1.

To get the connections back at the next start, tick **Save/Restore CAN bus
connections** in **File > Preferences**. Step 1 is still needed first.

## 3. Look at the traffic

![Frame list with CAN FD frames from both channels](images/savvycan-frames.png)

*Example data in the generator's format, loaded from a file.*

| To do this | Use |
| --- | --- |
| Follow the newest frames | **Auto Scroll Window** |
| See one line per ID with its latest data | **Overwrite Mode** |
| Show only some IDs or one channel | the **Frame Filtering** and **Bus Filtering** lists |
| Freeze the capture, or start empty | **Suspend Capturing**, **Clear Frames** |
| Spot changing bytes | **RE Tools > Sniffer** |
| Plot a value over time | **RE Tools > New Graphing Window** |
| Show signal names and values | load a DBC in **File > DBC File Manager**, then tick **Interpret Frames** |

In the **Type** column, `D` is a data frame sent as CAN FD and `DB` is CAN FD
with bit rate switch. Time stamps are the PC's arrival times, because BA2 sends
none yet. Don't use them for exact timing between frames.

## 4. Save and reload

- **File > Save Log File** saves what is in the list. Keep the first format
  (GVRET, `.csv`), SavvyCAN's own.
- **File > Start Continuous Logging** writes to a file while capturing. Choose it
  again (**Cease Continuous Logging**) to stop.
- **File > Load Log File** (Ctrl+O) opens a saved log.

For a long capture at high load, record with `candump` and open the file in
SavvyCAN afterwards. How many frames per second SavvyCAN keeps up with live has
not been measured.

```bash
candump -L can0 can1 > capture.log     # stop with Ctrl+C, then load it with Ctrl+O
```

## Test traffic from the CAN generator

Rig tests leave the generator paused, so an empty window often just means that
nothing is being sent. From the root of this repository, start 1M/5M traffic at
25% load:

```bash
GEN=$(ls /dev/serial/by-id/usb-BusAnalizer_BusAnalizer_CAN_generator_*-if00)
python3 hil/serial_tool.py send --port "$GEN" --line "" --line "can fd 1m 5m" --line 25
```

You should see ID `0x100` with 64 bytes; the first four bytes count up. Pause it
again with `--line "" --line 0`. All commands are in the generator's
[USAGE.md](https://github.com/bogdan-tirzioru/BusAnalizer/blob/master/generator_CAN/USAGE.md).

Don't run this or step 1 while a Jenkins rig test is running, because it uses
the same generator and interfaces.

## If something is wrong

| What you see | Check |
| --- | --- |
| No `can0` | USB cable on J1; the firmware must have `BA2_USB_CLASS` set to `BA2_USB_CLASS_GS_USB` (default). `lsusb` should list `1209:2323`. |
| SavvyCAN doesn't connect | `ip -br link show can0` must say `UP`. If not, repeat step 1, then **Reset Selected Device**. |
| `candump can0` shows nothing either | Generator paused, wrong bit rate, or the wrong connector (J4 is `can0`, J5 is `can1`). |
| `candump` shows frames, SavvyCAN doesn't | CAN-FD not ticked, **Suspend Capturing** active, or the ID or bus unticked in the filter lists. |
| A frame is missing after a long pause | SavvyCAN reopens the interface when nothing arrives for about 5 s and can miss a frame then. Use `candump` for buses with rare messages. |
| Frames missing after bus errors, or with very short FD frames at full load | Known BA2 limits: HW-018 in [HW_ISSUES.md](HW_ISSUES.md) and the `limits` suite in [hil/README.md](../hil/README.md). |
