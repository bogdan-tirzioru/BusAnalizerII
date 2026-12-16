# Rev B bring-up firmware (MCU alive check)

Minimal firmware to confirm that the STM32H735 on a partly assembled Rev B
board runs. Everything except the console is left untouched.

## How it is selected

`firmBoard735/Core/Inc/main.h` defines `BA2_BRINGUP_MINIMAL` (1 on this
branch). With 1, `main()` calls `Bringup_Run()` (`Core/Src/bringup.c`)
before any CubeMX init, and never returns. Set it to 0 (or build with
`-DBA2_BRINGUP_MINIMAL=0`) to get the normal firmware back. No CubeMX
regeneration is needed, so the Jenkins build works as is.

## What runs

| Item | Setting |
|------|---------|
| Supply | `PWR_LDO_SUPPLY` (Rev B: SMPS pins to VSS, VDDLDO = +3V3) |
| System clock | HSI 64 MHz, reset clock tree, no PLL |
| Console | USART1, PB14 TX / PB15 RX, AF4, 115200 8N1, polled |
| LEDs | PE4 LED0 heartbeat 1 Hz, PE3 LED1 toggles on RX (only if D1/R17, D2/R19 are fitted) |
| HSE probe | Q3 8 MHz, once at boot and on `e`; turned off again |
| LSE probe | Q2 32.768 kHz, on `l` only (up to ~5 s) |

Not touched: FDCAN1/3, OCTOSPI/HyperRAM, SDMMC, USB HS / USB3300 (PD8, PD9
stay as reset-state inputs), RTC, DMA, MPU, caches.

## Wiring

SV1: pin 2 = MCU TX, pin 4 = MCU RX, pin 5/6 = GND. Use a 3.3 V USB-UART
adapter with its power pins **not** connected (SV1 pin 1 = +5V and pin 3 =
+3V3 would back-feed the board, HW-007).

## Expected output

```
BA2: MCU alive, console up
Supply config: LDO OK
========================================
 BA2 Rev B bring-up
 ...
Device ID    : 0x483 (STM32H72x/73x)
Revision ID  : 0x....
Unique ID    : ........-........-........
Flash size   : 1024 KB
SYSCLK       : 64000000 Hz (HSI)
...
HSE probe (Q3, expect 8 MHz crystal) ... READY
alive 1 s, rx 0
alive 2 s, rx 0
```

Keys: `h` help, `i` banner again, `e` HSE probe, `l` LSE probe, `R` reset.
Anything else is echoed.

## If nothing comes out

1. Check +3V3 and the HW-006 workaround (PDR_ON pin 142 bridged to pin 143)
   before power-up.
2. Connect a probe over J2 (SWD). If the core halts and reads registers, the
   MCU is alive and the problem is the UART path.
3. Check the BOOT0 switch S1 is off (R1 pulls BOOT0 low).
