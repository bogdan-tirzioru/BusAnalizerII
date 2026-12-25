# BusAnalyzer II Rev B — Pin-by-pin interface audit

**Date:** 2026-11-29
**Board:** Rev B (PCBs ordered, not yet assembled; nothing here is measured on hardware)
**MCU:** STM32H735ZGT6, LQFP144 (BOM orders STM32H725ZET6, same LQFP144 pinout, see HW-009)

## Sources

| Source | What was used |
|---|---|
| Layout netlist | `layout/busanalizer/Project Outputs for BusAnalizer/busanaliz2.PcbDoc`, `Pads6`/`Nets6`/`Components6` streams (master `c9df802`) |
| Schematic pin names | `busanalizer.SchDoc` (same folder), pin records of IC1…U2 |
| BOM | `BusAnalizerBOM.xlsx` (same folder) |
| CubeMX config | `firmBoard735/firmBoard735.ioc` (last change `e0dd207` "same work on rev b") |
| Generated code | `firmBoard735/Core/Src/main.c`, `Core/Inc/main.h`, `Core/Src/stm32h7xx_hal_msp.c`, `USB_DEVICE/Target/usbd_conf.c`, `USB_DEVICE/App/usb_device.c` (master `c9df802`; last regenerated 2026-10-30, before Rev B) |
| ST documents | DS13312 Rev 2 (`AN/735/stm32h735zg.pdf`), RM0468 Rev 2, errata ES0491 (`AN/735/dm00625312…pdf`) |
| Peripheral datasheets | USB3300 DS00001783C + hardware design checklist, ADM3055E datasheet, Infineon S70KL1281 HyperRAM datasheet (all in `AN/`) |

**Method.** Each IC1 pad was read from the layout netlist with its net and every other pad on that net. The netlist was compared with the `.ioc` signal and the GPIO/AF setup in the generated code. Alternate functions were checked against the CubeMX assignment (which CubeMX validates against its MCU database) and the AF number in the code. Power and special pins were checked against DS13312 and RM0468. Peripheral pins were checked against their datasheets.

**Result legend:** OK = netlist, `.ioc`, code and datasheet agree. **FW-STALE** = `.ioc` is right for Rev B but the checked-in code still has the Rev A pin. **FW-GAP** = the board has it but the firmware does not set it up. **HW** = hardware problem (logged in `docs/HW_ISSUES.md`). NOTE = worth knowing, no action needed.

## Summary of mismatches

The `.ioc` matches the Rev B netlist on every connected pin except USB FS (PA11/PA12), which is not configured. The problems are in the checked-in code and in a few hardware details.

**Firmware (fix by regenerating from the `.ioc` and adding USB FS):**

| # | Pin | Rev B board | Checked-in code | Effect on Rev B if flashed as-is |
|---|---|---|---|---|
| F1 | PD0 / PD1 (112/113) | FDCAN1 RX/TX to ADM3055E | FDCAN1 on PA11/PA12 (AF9) | CAN1 dead. FDCAN1_TX drives PA12 = USB FS D+. |
| F2 | PD3 (115) | FD1_STBM, R29 3.3 kΩ pull-up | FD1_STBM on PA10 | PD3 floats, R29 holds the ADM3055E in standby. CAN1 dead. |
| F3 | PD8 (76) | USB3300 RESET (active high, R20 pull-down) | USB_PHY_RESET on PC7 | PHY reset is never pulsed. It still comes out of reset through R20 and POR. |
| F4 | PD9 (77) | X1 oscillator EN, R2 pull-up | Not set up | Fine by default (R2 keeps X1 on), but firmware cannot gate the clock. |
| F5 | PA11 / PA12 (100/101) | USB FS DM/DP to micro-USB via R15/R16 10 Ω | Not in `.ioc`, no USB_OTG_FS | USB FS backup port has no firmware. |
| F6 | PB4 (131) | Not connected | `.ioc` JTAG_5_pins reserves PB4 as NJTRST | Harmless. J2 is a 10-pin Cortex header with no nTRST. Switch to JTAG 4-pin or SWD to free PB4. |

**Hardware (all in `docs/HW_ISSUES.md`):**

| ID | Pin(s) | Problem | New? |
|---|---|---|---|
| HW-001 | 90, 91 | VDD50USB / VDD33USB unconnected, USB FS PHY unpowered | Existing |
| HW-006 | 142 | PDR_ON floating | Existing |
| HW-008 | 68 | VCAP_1 not tied to VCAP_2/VCAP_3 (DS13312 Table 15 note 3: "must be connected") | Existing |
| HW-011 | 30, 31 | ULPI DIR/NXT on analog-only PC2_C/PC3_C | Existing |
| HW-012 | IC2.4, USB1 | USB3300 VBUS sense taken from the shared +5V rail, not from the USB-C VBUS; the FS port has no VBUS sense | **New** |
| HW-013 | IC2.29 | USB3300 VDDA1.8 has 4.7 µF only; datasheet asks for 0.1 µF in parallel | **New** |
| HW-014 | U2.5 | U2 must be a TJA1044 variant with a VIO pin; fitted TJA1044GT/3 confirmed as the right part | Closed 2026-12-24 |

Every other interface (OCTOSPI/HyperRAM, USB HS ULPI data/clock/STP, SDMMC1, FDCAN3, USART1, debug, clocks, LEDs, BOOT0, NRST) is consistent across netlist, `.ioc`, code and datasheets.

---

## 1. USB HS — USB3300 ULPI PHY (IC2)

| Pin | Pad | Net | Connects to | `.ioc` | Code (`usbd_conf.c`) | Result |
|---|---|---|---|---|---|---|
| 44 | PA5 | ULPI_CK | IC2.14 CLKOUT | USB_OTG_HS_ULPI_CK | AF10, VERY_HIGH, no pull | OK |
| 28 | PC0 | ULPI_STP | IC2.13 STP | USB_OTG_HS_ULPI_STP | AF10, VERY_HIGH; `usb_device.c` holds STP high as GPIO during PHY reset | OK |
| 30 | PC2_C | ULPI_DIR | IC2.12 DIR, test pad | USB_OTG_HS_ULPI_DIR | AF10, VERY_HIGH; analog switch closed (`HAL_SYSCFG_AnalogSwitchConfig`) | **HW-011** |
| 31 | PC3_C | ULPI_NXT | IC2.11 NXT, test pad | USB_OTG_HS_ULPI_NXT | AF10, VERY_HIGH; analog switch closed | **HW-011** |
| 40 | PA3 | ULPI_D0 | IC2.24 DATA0, test pad | ULPI_D0 | AF10, VERY_HIGH | OK |
| 49 | PB0 | ULPI_D1 | IC2.23 DATA1, test pad | ULPI_D1 | AF10, VERY_HIGH | OK |
| 50 | PB1 | ULPI_D2 | IC2.22 DATA2, test pad | ULPI_D2 | AF10, VERY_HIGH | OK |
| 66 | PB10 | ULPI_D3 | IC2.21 DATA3, test pad | ULPI_D3 | AF10, VERY_HIGH | OK |
| 67 | PB11 | ULPI_D4 | IC2.20 DATA4, test pad | ULPI_D4 | AF10, VERY_HIGH | OK |
| 72 | PB12 | ULPI_D5 | IC2.19 DATA5, test pad | ULPI_D5 | AF10, VERY_HIGH | OK |
| 73 | PB13 | ULPI_D6 | IC2.18 DATA6, test pad | ULPI_D6 | AF10, VERY_HIGH | OK |
| 132 | PB5 | ULPI_D7 | IC2.17 DATA7, test pad | ULPI_D7 | AF10, VERY_HIGH | OK |
| 76 | PD8 | USB_PH_RESET | IC2.9 RESET, R20 10 kΩ to GND | GPIO_Output USB_PH_RESET | Code drives **PC7** | **FW-STALE (F3)** |
| 77 | PD9 | USB_EN_OSC | X1.1 EN, R2 10 kΩ to +3V3 | GPIO_Output USB_EN_OSC | Not in code | **FW-GAP (F4)** |

USB3300 side pins:

| IC2 pin | Name | Net / part | Datasheet requirement | Result |
|---|---|---|---|---|
| 28 / 27 | XI / XO | X1 out via R5 (no value) and Q1 crystal, R6 1 MΩ, C5/C9 | 24 MHz on XI; XO floats with an external clock | Design option HW-004; R5 value HW-009 |
| 32 | RBIAS | R13 12 kΩ to GND | 12.0 kΩ ±1 % to GND | OK (check BOM tolerance) |
| 31 | REG_EN | +3V3 | High = internal 1.8 V regulators on | OK |
| 15, 26 | VDD1.8 | VDD18_1, C11 4.7 µF | Pins 15 and 26 tied, 4.7 µF, not tied to VDDA1.8 | OK |
| 29 | VDDA1.8 | C6 4.7 µF only | 0.1 µF + 4.7 µF in parallel, not tied to VDD1.8 | **HW-013** |
| 6, 16, 25, 30 | VDD3.3 | +3V3 | 0.1 µF bypass each | NOTE: not traced to individual caps |
| 4 | VBUS | R14 10 kΩ from **+5V** | RVBUS 820 Ω–10 kΩ from the port VBUS | Value OK; source **HW-012** |
| 5 | ID | NC | Device-only: may float | OK |
| 3 | CPEN | NC | Output, host only | OK |
| 10 | EXTVBUS | NC | Internal pull-down while UseExternalVbusIndicator = 0 | OK |
| 9 | RESET | PD8, R20 pull-down | Active high; float or GND if unused | OK (see F3) |
| 7 / 8 | DP / DM | J1 A6/B6, A7/B7 (both USB-C orientations) | — | OK |
| — | J1 CC1/CC2 | R3/R4 5.1 kΩ to GND | UFP Rd = 5.1 kΩ | OK |

Firmware: `phy_itface = USB_OTG_ULPI_PHY`, `vbus_sensing_enable = DISABLE`, `use_external_vbus = DISABLE`. No USB OTG HS ULPI items in the errata.

## 2. USB FS — internal PHY (USB1 micro-USB)

| Pin | Pad | Net | Connects to | `.ioc` | Code | Result |
|---|---|---|---|---|---|---|
| 100 | PA11 | USB_FS_DM | R15 10 Ω → USB1 D− | Not configured | Configured as FDCAN1_RX (Rev A) | **FW-GAP (F5)**, **FW-STALE (F1)** |
| 101 | PA12 | USB_FS_DP | R16 10 Ω → USB1 D+ | Not configured | Configured as FDCAN1_TX (Rev A) | **FW-GAP (F5)**, **FW-STALE (F1)** |
| 91 | VDD33USB | none | — | — | — | **HW-001** |
| 90 | VDD50USB | none | — | — | — | **HW-001** |
| 98 | PA9 | none | No VBUS sense from USB1 | — | — | NOTE: use `vbus_sensing_enable = DISABLE`; see HW-012 |

USB1 VBUS goes through L2 onto the common +5V rail (HW-007). ID is unconnected (device only, OK). Shield PAD1–6 to GND through R21 1 MΩ ∥ C30 4.7 nF.

## 3. OCTOSPI1 — HyperRAM (IC3, S70KL1281, 3.0 V)

| Pin | Pad | Net | IC3 ball | `.ioc` | Code (`HAL_OSPI_MspInit`) | Result |
|---|---|---|---|---|---|---|
| 39 | PA2 | OCTO_IO0 | D3 DQ0 | OCTOSPIM_P1_IO0 | AF6, VERY_HIGH | OK |
| 23 | PF9 | OCTO_IO1 | D2 DQ1 | OCTOSPIM_P1_IO1 | AF10, VERY_HIGH | OK |
| 1 | PE2 | OCTO_IO2 | C4 DQ2 | OCTOSPIM_P1_IO2 | AF9, VERY_HIGH | OK |
| 38 | PA1 | OCTO_IO3 | D4 DQ3 | OCTOSPIM_P1_IO3 | AF9, VERY_HIGH | OK |
| 29 | PC1 | OCTO_IO4 | D5 DQ4 | OCTOSPIM_P1_IO4 | AF10, VERY_HIGH | OK |
| 58 | PE8 | OCTO_IO5 | E3 DQ5 | OCTOSPIM_P1_IO5 | AF10, VERY_HIGH | OK |
| 59 | PE9 | OCTO_IO6 | E2 DQ6 | OCTOSPIM_P1_IO6 | AF10, VERY_HIGH | OK |
| 60 | PE10 | OCTO_IO7 | E1 DQ7 | OCTOSPIM_P1_IO7 | AF10, VERY_HIGH | OK |
| 24 | PF10 | OCTO_CLK | B2 CK | OCTOSPIM_P1_CLK | AF9, VERY_HIGH | OK |
| 48 | PC5 | OCTO_DQS | C3 RWDS | OCTOSPIM_P1_DQS | AF10, VERY_HIGH | OK |
| 61 | PE11 | OCTO_NCS | A3 CS#, R27 10 kΩ to +3V3 | OCTOSPIM_P1_NCS | AF11, VERY_HIGH | OK |
| 27 | NRST | RESET | A4 RESET# | — | — | OK (HyperRAM resets with the MCU) |

IC3 other balls: CK# (B1) to GND — the datasheet says CK# is not used on 3.0 V parts, OK. VCC/VCCQ on +3V3 (3.0 V part, OK). RFU balls unconnected, as the datasheet requires. BOM orders S70KL1282DPBHI020 instead of S70KL1281DABHI023 (the 1281 is NRND); check the 1282 ball-out matches before assembly.

Errata ES0491 §2.7 (OCTOSPI): hybrid-wrap is not functional (2.7.2, 2.7.3), and reads without DQS are sampled wrong (2.7.5). The design uses DQS, so 2.7.5 does not apply. Avoid hybrid wrap in firmware.

## 4. FDCAN1 — isolated CAN1 (IC4 ADM3055E, J5)

| Pin | Pad | Net | Connects to | `.ioc` | Code | Result |
|---|---|---|---|---|---|---|
| 112 | PD0 | FD1_CANRX | IC4.5 RXD, test pad | FDCAN1_RX | **PA11** AF9 | **FW-STALE (F1)** |
| 113 | PD1 | FD1_CANTX | IC4.7 TXD, test pad | FDCAN1_TX | **PA12** AF9 | **FW-STALE (F1)** |
| 115 | PD3 | FD1_STBM | IC4.8 STBY, R29 3.3 kΩ to +3V3, test pad | GPIO_Output FD1_STBM | **PA10** | **FW-STALE (F2)** |

ADM3055E pins: VCC (3) = +5V, VIO (4) = +3V3, so logic levels are 3.3 V, OK. SILENT (6) is unconnected; it has an internal pull-down, so the part is in normal mode, OK. Listen-only is done in the FDCAN (`.ioc` FDCAN1 Mode = BUS_MONITORING). AUXIN (9) is unconnected; the AUX channel is unused. RS (12) is tied to GND2, so full-speed mode, OK. VISOOUT→VISOIN through L4 and GNDISO→GND2 through L3, as in the datasheet. STBY high = standby, so R29 holds CAN1 off until firmware drives PD3 low. Isolation bridging: HW-002. Termination: HW-010.

## 5. FDCAN3 — CAN2 (U2 TJA1044, J4)

| Pin | Pad | Net | Connects to | `.ioc` | Code | Result |
|---|---|---|---|---|---|---|
| 20 | PF6 | FD2_CANRX | U2.4 RXD | FDCAN3_RX | AF2, LOW | OK (DS13312 AF table: PF6 = FDCAN3_RX) |
| 21 | PF7 | FD2_CANTX | U2.1 TXD | FDCAN3_TX | AF2, LOW | OK (PF7 = FDCAN3_TX) |
| 22 | PF8 | FD2_STBM | U2.8 STB, R28 3.3 kΩ to +3V3 | GPIO_Output FD2_STBM | Output PP, set low at init | OK |

U2 VCC (3) = +5V, pin 5 (VIO in the schematic) = +3V3. That only works if the fitted part has a VIO pin. Board #1 has a TJA1044GT/3, which has one; Bogdan confirmed the part on 2026-12-24. **HW-014, closed.**

FDCAN errata (ES0491 §2.19): edge filtering can desync on FD frames (2.19.1, keep EFBI off), Tx FIFO order can invert (2.19.2), DAR retransmit failure (2.19.3). These are firmware items, not pin items.

## 6. SDMMC1 — microSD (J3)

| Pin | Pad | Net | Connects to | `.ioc` | Code | Result |
|---|---|---|---|---|---|---|
| 95 | PC8 | SD_D0 | J3.7, R22 47 kΩ to +3V3 | SDMMC1_D0 | AF12, VERY_HIGH, no pull | OK |
| 96 | PC9 | SD_D1 | J3.8, R26 47 kΩ | SDMMC1_D1 | AF12 | OK |
| 109 | PC10 | SD_D2 | J3.1, R23 47 kΩ | SDMMC1_D2 | AF12 | OK |
| 110 | PC11 | SD_D3 | J3.2, R24 47 kΩ | SDMMC1_D3 | AF12 | OK |
| 111 | PC12 | SD_CLK | J3.5 | SDMMC1_CK | AF12 | OK |
| 114 | PD2 | SD_CMD | J3.3, R25 47 kΩ | SDMMC1_CMD | AF12 | OK |

J3.4 = +3V3 (VDD), J3.6 = GND. J3 pins 9–12 are all on GND, so there is no card-detect signal (NOTE). The card supply is not switched.

## 7. USART1 — console (SV1)

| Pin | Pad | Net | Connects to | `.ioc` | Code | Result |
|---|---|---|---|---|---|---|
| 74 | PB14 | USART_TX | SV1.2 | USART1_TX | AF4, LOW | OK |
| 75 | PB15 | USART_RX | SV1.4 | USART1_RX | AF4, LOW | OK |

SV1: 1 = +5V, 3 = +3V3, 5/6 = GND. NOTE: an adapter that supplies power on pin 1 or pin 3 will back-feed the board rails (see HW-007). Use a USB-UART adapter with its power pins unconnected.

## 8. Debug — J2 (10-pin Cortex debug, FTSH-105)

| Pin | Pad | Net | J2 | Pull | `.ioc` | Result |
|---|---|---|---|---|---|---|
| 102 | PA13 | JTMS | 2 SWDIO/TMS | R9 10 kΩ to +3V3 | DEBUG_JTMS-SWDIO | OK |
| 107 | PA14 | JTCLK | 4 SWCLK/TCK | R11 10 kΩ to GND | DEBUG_JTCK-SWCLK | OK |
| 130 | PB3 | JTDO | 6 SWO/TDO | R12 10 kΩ to +3V3 | DEBUG_JTDO-SWO | OK |
| 108 | PA15 | JTDI | 8 TDI | R7 10 kΩ to +3V3 | DEBUG_JTDI | OK |
| 27 | NRST | RESET | 10 nRESET | R8 10 kΩ to +3V3, C7 100 nF, S2 button | — | OK |
| 131 | PB4 | — | — | — | DEBUG_JTRST | NOTE (F6) |

J2.1 = +3V3 (VTref), J2.3/5/9 = GND, J2.7 = key/NC. This matches the standard Cortex 10-pin layout.

## 9. Clocks

| Pin | Pad | Net | Connects to | `.ioc` / code | Result |
|---|---|---|---|---|---|
| 25 | PH0-OSC_IN | NetC27_1 | Q3.1, C27 20 pF, R18 1 MΩ | HSE crystal, `HSE_VALUE` 8 MHz, PLLM 1 / PLLN 66 / PLLP 1 → 528 MHz, PLLQ 11 → 48 MHz, VOS0 | OK if Q3 = 8 MHz (HW-009) |
| 26 | PH1-OSC_OUT | NetC28_1 | Q3.3, C28 20 pF, R18 | — | OK |
| 10 | PC14-OSC32_IN | NetC17_2 | Q2, C17 10 pF | LSE on, drive HIGH (BA2_LSE_DRIVE) | OK |
| 11 | PC15-OSC32_OUT | NetC18_2 | Q2, C18 10 pF | — | OK |

R18 (1 MΩ across the HSE crystal) is not needed with the H7 oscillator but does no harm. The C27/C28 and C17/C18 values against the crystals' load capacitance could not be checked because the BOM has no crystal part numbers.

## 10. GPIO — LEDs, BOOT0

| Pin | Pad | Net | Connects to | `.ioc` | Code | Result |
|---|---|---|---|---|---|---|
| 3 | PE4 | LED0 | R17 100 Ω → D1 → GND | GPIO_Output LED0 | PE4 output PP | OK (about 13 mA) |
| 2 | PE3 | LED1 | R19 100 Ω → D2 → GND | GPIO_Output LED1 | PE3 output PP | OK |
| 135 | BOOT0 | NetIC1_135 | R1 10 kΩ to GND, S1 to +3V3 | — | — | OK |

## 11. Power and special pins

| Pin(s) | Name | Net | Requirement (DS13312 / RM0468) | Result |
|---|---|---|---|---|
| 7, 13, 19, 32, 42, 56, 71, 79, 92, 106, 119, 129, 144 | VDD_1…13 | +3V3 | 1.62–3.6 V, 100 nF each | OK |
| 6, 12, 18, 33, 41, 55, 69, 80, 89, 104, 118, 128, 141 | VSS | DGND | — | OK |
| 70, 105, 143 | VDDLDO_1…3 | +3V3 | LDO supply: VDDLDO = VDD | OK |
| 14, 15, 16, 17 | VSSSMPS, VLXSMPS, VDDSMPS, VFBSMPS | DGND | RM0468 Fig. 19 config 1 (LDO supply): SMPS pins to VSS | OK; code uses `PWR_LDO_SUPPLY`, `.ioc` SupplySource = PWR_LDO_SUPPLY |
| 68 | VCAP_1 | C36 2.2 µF only | All VCAP pins tied together, 2 × 2.2 µF total | **HW-008** |
| 103, 140 | VCAP_2, VCAP_3 | VCAP2, C15 2.2 µF | as above | see HW-008 |
| 34 | VSSA | DGND | — | OK |
| 35 | VREF+ | +3V3 | VREF+ ≤ VDDA | OK (no filtering; fine because the ADC is unused) |
| 36 | VDDA | +3V3 | Must be powered even if ADC unused | OK |
| 8 | VBAT | +3V3 | Tie to VDD if no battery | OK (RTC is not backed up) |
| 142 | PDR_ON | none | VDD or VSS only | **HW-006** |
| 27 | NRST | RESET | Internal pull-up, 100 nF recommended | OK |
| 90, 91 | VDD50USB, VDD33USB | none | VDD33USB = 3.0–3.6 V for the USB FS PHY | **HW-001** |

## 12. Unused MCU pins

No net on the board and not used in the `.ioc`: PE5, PE6, PC13, PA0, PA4, PA6, PA7, PC4, PB2, PF11, PF14, PF15, PE7, PE12–PE15, PD10–PD15, PG6–PG14, PC6, PC7, PA8, PA9, PA10, PD4–PD7, PB6–PB9, PE0, PE1, PB4 (reserved as NJTRST, see F6).

PC7 and PA10 are still driven as outputs by the stale code (F2, F3). They are unconnected on Rev B, so this is harmless. Leave the unused pins in analog mode for lower power.

## 13. Errata cross-check (ES0491)

| Area | Errata | Applies? |
|---|---|---|
| OCTOSPI | 2.7.2/2.7.3 hybrid wrap; 2.7.5 reads without DQS; 2.7.8 single/dual/quad with DQS | Avoid hybrid wrap. The rest does not apply (octal HyperBus with DQS) |
| FDCAN | 2.19.1 edge filtering; 2.19.2 Tx FIFO inversion; 2.19.3 DAR | Firmware settings only |
| USART | 2.17.2 data corruption on a noisy RX line; 2.4.1/2.17.3 DMA lock | Console only, low risk |
| USB OTG HS/FS, SDMMC, GPIO, analog switch | None listed | — |

## How to reproduce

The netlist dump was made with `olefile`: read `Nets6/Data` and `Components6/Data` as length-prefixed `|KEY=VALUE|` records, then walk `Pads6/Data` records (type byte, six length-prefixed blocks; block 0 = pad name, block 4 offset 3 = net index, offset 7 = component index). Schematic pin names come from `busanalizer.SchDoc` `FileHeader` records `RECORD=2` (pin) owned by `RECORD=1` (component).
