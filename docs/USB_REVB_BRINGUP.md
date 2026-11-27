# BA2 Rev B USB HS bring-up test

Test plan (stages, pass criteria, triage): BA2 Rev B USB bring-up plan,
https://claude.ai/artifact/8w2HGRmjdHLHU6aApm4WxT

## Rev B assumptions

- USB3300 RESET on PD8 (`USB_PH_RESET`, active high, R20 10k pull-down).
- 24 MHz **oscillator X1** fitted (ASV-24.000MHz), EN on PD9 (`USB_EN_OSC`,
  R2 10k pull-up), output to XI through R5. Crystal Q1 is **not** fitted.
- C5/C9 are fitted at 33 pF. With Q1 absent, C5 loads the X1 output on XI
  through R5; check the 24 MHz edge at XI during stage 1.
- `firmBoard735.ioc` already maps PD8/PD9, but the generated code still
  drives PC7 (Rev A). The test module drives PD8/PD9 itself, so it works
  before and after CubeMX regeneration.

## Firmware

Files: `firmBoard735/USB_DEVICE/App/usb_revb_bringup.c/.h`, hooked into
`usb_device.c` behind `BA2_USB_BRINGUP_TEST`.

Enable: CubeIDE > Project Properties > C/C++ Build > Settings > MCU GCC
Compiler > Preprocessor, add `BA2_USB_BRINGUP_TEST=1`. With the symbol
absent or 0 the firmware behaves exactly as before.

Stages, all reported on USART1 as `BRINGUP <stage> <verdict> key=value`:

1. `CLK` / `OSCEN`: CLKOUT on PA5 measured with TIM2_ETR against the CPU
   clock (60 MHz +-500 ppm); PD9 low must stop the reference.
2. `RST`: PD8 reset pulse with STP high, CLKOUT re-checked before release,
   DIR must settle low within 10 ms.
3. `ULPI`: USB3300 ID (0424:0004) twice and a scratch-register walking-ones
   test, via the undocumented OTG_HS viewport (timeouts are INCONCLUSIVE).
4. `ENUM`: time from `USBD_Start()` to configured state, and HS speed.
   The forced disconnect/reconnect is skipped in this build.

Then `BRINGUP SUMMARY PASS|FAIL ...`. Build options (`BA2_BRINGUP_*`) are at
the top of `usb_revb_bringup.c`.

Status: compiles clean with `-Wall -Wextra` for STM32H735 against this
project's headers; not yet run on hardware.

## Host cold-start campaign

`scripts/revb_usb_coldstart.py` power-cycles the board's hub port with
`uhubctl`, checks enumeration at 480 Mbit/s, scans dmesg for `-71` and
similar errors, runs a CDC echo of 1/64/511/512/513/4096 bytes, collects the
BRINGUP lines and writes one CSV row per cycle.

```bash
pip install pyserial
./scripts/revb_usb_coldstart.py --cycles 50 --hub 1-1 --port 3 \
    --uart /dev/serial/by-id/<usb-uart-adapter> --csv runs/<board-uid>.csv
```

Disconnect the SWD debugger first, and connect only TX/RX/GND of the UART
adapter so nothing back-powers the board.
