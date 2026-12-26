# BusAnalyzer II — Hardware Issues Log

Problems found on built or reviewed boards, to be fixed in the next hardware revision.
New issues get the next free ID and go under **To be reviewed** until confirmed. Move an issue to **Confirmed** once Bogdan confirms it; IDs never change.

**Revision scope:** Rev B covers function and performance only; ESD protection and EMC were out of scope for it. A Rev C, if built, will add ESD and EMC and fix the hardware bugs logged here (Bogdan, 2026-11-28).

**Status values:** `Open` (fix not yet in the design), `Fixed in design` (corrected in schematic/layout, not yet built), `Verified` (fix confirmed on a built board), `Design option` (intentional, not a defect; decision pending), `Won't fix`.

**Source values:** `Hardware` (seen on a real board), `Review` (found in a design review, not yet confirmed on hardware).

## Summary

**Confirmed**

| ID | Rev found | Area | Title | Source | Status | Fix in |
|----|-----------|------|-------|--------|--------|--------|
| HW-001 | Rev B | MCU power / USB FS | VDD33USB (pin 91) and VDD50USB (pin 90) unconnected | Review (design check) | Open | Rev C |
| HW-002 | Rev B | CAN1 isolation | CAN1 isolation barrier bridged by planes and traces | Review, confirmed by designer | Open | Rev C |
| HW-005 | Rev B | USB ESD / EMC | No USB ESD protection | Review, confirmed by designer | Open | Rev C |
| HW-014 | Rev B | CAN2 transceiver | U2 must be a TJA1044 variant with VIO on pin 5; the fitted TJA1044GT/3 is the right part | Review (pin audit), confirmed by designer | Verified (closed 2026-12-24) | None needed |
| HW-015 | Rev B | CAN1 isolation power | ADM3055E VCC (pin 3) has no decoupling; isoPower converter does not start | Hardware | Open (reworked on #1) | Rev B rework, Rev C |

**To be reviewed**

| ID | Rev found | Area | Title | Source | Status | Fix in |
|----|-----------|------|-------|--------|--------|--------|
| HW-003 | Rev B | USB test access | Too few test pads in the USB block | Review | Open | Rev C |
| HW-006 | Rev B | MCU power / reset | PDR_ON (pin 142) left floating | Review | Open | Rev C |
| HW-007 | Rev B | Power input | USB-C VBUS, micro-USB VBUS and SV1 +5V tied together with no isolation | Review | Open | Rev C |
| HW-008 | Rev B | MCU power | VCAP_1 (pin 68) not tied to VCAP_2/VCAP_3 | Review | Open | Rev C |
| HW-009 | Rev B | BOM | BOM values missing or mismatched (R5, Q3, Res2 lines, IC1 order code) | Review | Open | Rev B build |
| HW-012 | Rev B | USB VBUS sense | USB3300 VBUS sense taken from shared +5V; FS port has no VBUS sense | Review (pin audit) | Open | Rev C |
| HW-013 | Rev B | USB3300 power | VDDA1.8 (IC2 pin 29) missing 0.1 µF in parallel with 4.7 µF | Review (pin audit) | Open | Rev C |
| HW-016 | Rev B | CAN FD 5 Mbit/s | HyperRAM signals disturb CAN reception: 0.1–4 % of CAN FD frames lost at 5 Mbit/s with fast HyperRAM pins | Hardware (HIL) | Open (firmware workaround) | Rev C |
| HW-017 | Rev B | CAN2 ESD protection | C43 behind D3 disturbs the first frame after a pause on CAN FD with 4 and 5 Mbit/s | Hardware (HIL) | Open (C43 removed on #1) | Rev C |
| HW-018 | Rev B | CAN receive after bus errors | Frames can be missed right after a bus error that comes at an unlucky moment | Hardware (HIL) | Open | To be decided |
| HW-019 | Rev B | CAN2 sending | Frames that J4 sends at 5 Mbit/s after a pause first fail and are repeated | Hardware (HIL) | Open | To be decided |

**Design options**

| ID | Rev found | Area | Title | Source | Status | Fix in |
|----|-----------|------|-------|--------|--------|--------|
| HW-004 | Rev B | USB3300 clock | Two 24 MHz source options (Q1 crystal and X1 oscillator) on PHY XI | Review | Design option | Rev C |
| HW-010 | Rev B | CAN | 124 Ω split termination always fitted on both channels | Review | Design option | Rev C |
| HW-011 | Rev B | USB HS / MCU package | ULPI DIR/NXT on analog-only PC2_C/PC3_C pads (LQFP144) | Review (datasheet) | Open | Rev C |

## Confirmed

Issues confirmed by Bogdan (on hardware or by design check). The open ones will be fixed in Rev C.

### HW-001 — VDD33USB (pin 91) and VDD50USB (pin 90) unconnected

- **Board:** Rev B, STM32H735ZG (LQFP144)
- **Found:** 2026-11-27
- **Source:** Review (design check; Rev B not yet built as of 2026-11-28)
- **Problem:** MCU pins 91 (VDD33USB, TP31) and 90 (VDD50USB, TP30) are unconnected stubs with no net. VDD33USB powers the internal USB FS PHY, so PA11/PA12 (USB FS on the micro-USB connector) cannot work.
- **Impact:** USB FS (the backup interface if USB HS through USB3300 fails) is dead.
- **Workaround on Rev B:** Hand rework: wire TP31 (pin 91) and TP30 (pin 90) to +3V3. Pin 92, adjacent, is +3V3.
- **Fix for next revision:**
  - [ ] Connect pin 91 (VDD33USB) to +3V3, with 100 nF + 1 µF decoupling placed at the pin.
  - [ ] Tie pin 90 (VDD50USB) to pin 91 (internal USB regulator bypassed).
  - [ ] Never connect pin 90 to +5V or VBUS.
- **Status:** Open

### HW-002 — CAN1 isolation barrier bridged

- **Board:** Rev B
- **Found:** 2026-11-27, Rev B pre-order review. Confirmed by Bogdan on 2026-11-28 as a real design issue.
- **Source:** Review, confirmed by designer
- **Problem:** The inner layers (L2 DGND and L3 +3V3 planes) extend across the CAN1 isolated area, and logic traces cross over it, bridging the ADM3055E isolation barrier.
- **Impact:** CAN1 is not galvanically isolated; creepage/clearance not met.
- **Fix for next revision:**
  - [ ] Remove all inner-layer copper (L2 and L3 planes) across the CAN1 isolation barrier, keeping the full gap under the ADM3055E.
  - [ ] Reroute any logic traces out of the isolated area.
  - [ ] Check creepage/clearance for CAN1 and CAN2.
- **Status:** Open (confirmed)

### HW-005 — No USB ESD protection

- **Board:** Rev B
- **Found:** 2026-11-27, Rev B pre-order review (split out of HW-003 on 2026-11-28)
- **Source:** Review, confirmed by Bogdan on 2026-11-28
- **Problem:** No ESD protection on the USB lines.
- **Scope:** ESD and EMC were out of scope for Rev B (function and performance only). Planned for Rev C (Bogdan, 2026-11-28).
- **Fix for next revision:**
  - [ ] Add a low-capacitance USB ESD array at the connector(s).
- **Status:** Open (planned for Rev C)

### HW-014 — TJA1044 variant must have a VIO pin

- **Board:** Rev B
- **Found:** 2026-11-29, pin-by-pin audit
- **Source:** Review (BOM), confirmed by Bogdan on 2026-12-24
- **Problem:** U2 is wired with VCC (pin 3) = +5V and pin 5 = +3V3 (VIO in the schematic). Only the VIO variants of the TJA1044 (TJA1044GT/3, TJA1044BT and TJA1044D) use pin 5 as VIO. On the plain TJA1044T and TJA1044GT, pin 5 is not connected. The TJA1044T is also only specified up to 1 Mbit/s. Sources: NXP TJA1044 data sheet and application hints AH1308.
- **Impact:** With a non-VIO part, RXD swings to 5 V (PF6 is 5 V tolerant, so it survives) and the 3.3 V TXD high level from PF7 may be below the transceiver's input threshold. CAN2 could fail to transmit.
- **Resolution:** Bogdan confirmed on 2026-12-24 that the fitted part is the right one. U2 on board #1 is marked A1044G3, which sellers list as TJA1044GT/3: it has VIO on pin 5 and is specified up to 5 Mbit/s. No board change is needed.
- **When ordering parts again:** order TJA1044GT/3. The pin audit found 771-TJA1044DT0Z in the BOM. That is also a VIO variant (AH1308), but its data rate is unclear: a distributor gives 5 Mbit/s, NXP's product page mentions 2 Mbit/s.
- **Status:** Verified (closed 2026-12-24)

### HW-015 — ADM3055E VCC has no decoupling, isolated supply does not start

- **Board:** Rev B, IC4 ADM3055E (CAN1, J5)
- **Found:** 2026-12-21, board #1 bring-up (Jenkins HIL builds #23 and #27: J5 received 0 frames while J4 on the same bus received all of them)
- **Source:** Hardware, confirmed by Bogdan on 2026-12-21
- **Problem:** IC4 pin 3 (VCC, +5V) has no capacitor in the schematic or the layout; the nearest +5V capacitor (C24) is about 34 mm away. The datasheet and the EVAL-ADM3055EEBZ guide (UG-1372) require 0.1 µF + 10 µF within 2 mm of pin 3, because the internal isoPower converter switches at about 180 MHz. VIO (pin 4) only has C1 100 nF, which the schematic draws on the X1 sheet and the BOM left unfitted.
- **Symptom:** VCC 4.9 V and VIO 3.3 V were correct, L3/L4 were connected and the isolated rail was not shorted, but VISOOUT (pin 19 to 20) read 0 V. With no bus-side supply, RXD stayed high, so FDCAN1 saw no traffic.
- **Rework (every Rev B board):** fit C1 100 nF, and solder a 0.1 µF ceramic directly across IC4 pins 3 and 2 with 10 µF in parallel. On board #1 this gave VISOOUT 5 V. Secure the 10 µF so its +5V lead cannot touch C1.
- **Fix for next revision:**
  - [ ] Add 0.1 µF (0402/0603, low ESR) + 10 µF between IC4 pin 3 and GND1 (pin 2), within 2 mm.
  - [ ] Add 0.01 µF + 0.1 µF at VIO (pin 4), and assign C1 to IC4 in the schematic.
  - [ ] Move C40/C41 (VISOOUT) and C46/C47 (VISOIN) to within 2 mm of their pins.
- **Status:** Open (reworked on board #1)

## To be reviewed

Issues found in design reviews and not yet confirmed. Review each one; move it to **Confirmed** or drop it.

### HW-003 — Too few test pads in the USB block

- **Board:** Rev B
- **Found:** 2026-11-27, Rev B pre-order review (not confirmed on hardware)
- **Source:** Review
- **Problem:** Only one test pad in the USB block.
- **Impact:** Bring-up and debugging of the USB3300 is harder.
- **Fix for next revision:**
  - [ ] Add test pads for USB3300 RESET, 24 MHz clock, 60 MHz ULPI CLKOUT, PHY supplies and VBUS.
- **Status:** Open (reported)

### HW-006 — PDR_ON (pin 142) left floating

- **Board:** Rev B, STM32H735ZG (LQFP144)
- **Found:** 2026-11-28, Rev B functional review (netlist from busanaliz2.PcbDoc)
- **Source:** Review
- **Problem:** Pin 142 (PDR_ON) has no net. AN5419 Table 2 allows only VDD (POR/PDR supervisor on) or VSS (supervisor off). Floating is not a valid state.
- **Impact:** The internal power-on/brown-out reset may be off or flip with noise. Expect unreliable start-up or no start.
- **Workaround on Rev B:** Solder-bridge pin 142 to pin 143 (VDDLDO_3, +3V3), which is the adjacent pin. Do this before first power-up.
- **Fix for next revision:**
  - [ ] Connect PDR_ON to +3V3.
- **Status:** Open

### HW-007 — Three +5V sources tied together

- **Board:** Rev B
- **Found:** 2026-11-28, Rev B functional review
- **Source:** Review
- **Problem:** USB-C VBUS (J1, via L1), micro-USB VBUS (USB1, via L2) and SV1 pin 1 all connect straight to +5V with no diode or switch.
- **Impact:** With two cables plugged in, two hosts' VBUS are shorted together, and current can back-feed into a PC port. The board itself works with either source alone.
- **Workaround on Rev B:** Use one power source at a time. If the FS backup port and the HS port must be tested together, lift L2 so the micro-USB port does not supply power.
- **Fix for next revision:**
  - [ ] Add an ideal-diode / power mux (or Schottky diodes) per input.
- **Status:** Open

### HW-008 — VCAP_1 not tied to the other VCAP pins

- **Board:** Rev B
- **Found:** 2026-11-28, Rev B functional review
- **Source:** Review
- **Problem:** VCAP_1 (pin 68) has its own net with C36 2.2 µF. VCAP_2 (103) and VCAP_3 (140) are tied together with C15 2.2 µF. AN5419 (LDO mode) says the VCAP pins must be connected together, with 2.2 µF ESR < 100 mΩ on the first two.
- **Impact:** Probably works, since every pin is decoupled, but it is outside ST's recommendation and core-supply ripple under load is not guaranteed.
- **Workaround on Rev B:** None needed for bring-up. If core instability appears at high clock, add a wire from C36 to C15.
- **Fix for next revision:**
  - [ ] Join all VCAP pins into one net.
- **Status:** Open

### HW-009 — BOM values missing or mismatched

- **Board:** Rev B
- **Found:** 2026-11-28, Rev B functional review (BusAnalizerBOM.xlsx vs schematic)
- **Source:** Review
- **Problem:**
  - R5 (X1 oscillator to USB3300 XI) has no value. If it is not fitted, the USB3300 has no clock.
  - Q3 (HSE crystal, ABM3B) has no frequency. Firmware assumes 8 MHz (HSE_VALUE, PLLM=1/PLLN=66).
  - R17/R19, R28/R29, R30/R31/R38/R39, R32–R35, R36/R37 show only "Res2" in the BOM. The values (100 Ω, 3.3 kΩ, 62 Ω, 0.1 Ω, 470 kΩ) are only in the schematic. On board #1 the resistor next to U2, most likely R28, is marked 335 (3.3 MΩ) instead of 332 (3.3 kΩ); check and replace it.
  - IC1 is STM32H735ZGT6 in the schematic, but the supplier part is 511-STM32H725ZET6 (512 KB flash instead of 1 MB, no crypto). The linker script assumes 1024 KB.
- **Fix:**
  - [ ] Before assembly: fit R5 = 0 Ω (or 22–33 Ω), Q3 = 8 MHz, and put the schematic values in the BOM.
  - [ ] If H725ZE is fitted, keep the firmware under 512 KB and select the right part in CubeMX.
- **Status:** Open

### HW-012 — USB VBUS sense not taken from the port

- **Board:** Rev B
- **Found:** 2026-11-29, pin-by-pin audit (`docs/PIN_AUDIT.md`)
- **Source:** Review
- **Problem:** USB3300 VBUS (IC2 pin 4) is fed through R14 10 kΩ from the common +5V rail, not from the USB-C VBUS (net USB_VBUS, J1 side of L1). +5V is also fed by the micro-USB port and SV1 (HW-007). The USB FS port has no VBUS sense at all (PA9 unconnected).
- **Impact:** When the board is powered from micro-USB or SV1, the PHY reports VBUS present even when no HS host is connected. A device that connects its D+ pull-up to an unpowered host back-drives that host, which USB 2.0 forbids. Firmware has VBUS sensing disabled, so it cannot tell a cable is unplugged.
- **Workaround on Rev B:** Power from the port being tested. Do not leave the HS cable plugged into an unpowered host.
- **Fix for next revision:**
  - [ ] Take R14 from USB_VBUS (J1 side of L1).
  - [ ] Add a divider from the micro-USB VBUS to PA9 (OTG_FS_VBUS) and enable VBUS sensing for FS.
- **Status:** Open

### HW-013 — USB3300 VDDA1.8 missing 0.1 µF

- **Board:** Rev B
- **Found:** 2026-11-29, pin-by-pin audit
- **Source:** Review (USB3300 datasheet DS00001783C, pin 29)
- **Problem:** VDDA1.8 (IC2 pin 29) has only C6 4.7 µF. The datasheet asks for a 0.1 µF capacitor near the pin in parallel with the 4.7 µF.
- **Impact:** Probably small. It may add noise on the analog 1.8 V rail of the PHY.
- **Workaround on Rev B:** Solder a 0402 100 nF across C6 if HS signal quality is poor.
- **Fix for next revision:**
  - [ ] Add 100 nF at pin 29.
- **Status:** Open

### HW-016 — CAN FD frames lost at 5 Mbit/s data rate

- **Board:** Rev B #1, J4 (U2 TJA1044, FDCAN3) and J5 (IC4 ADM3055E, FDCAN1)
- **Found:** 2026-12-21, Jenkins HIL against the BA1 generator_CAN (CAN FD + BRS, 64-byte frames, 50 % load)
- **Source:** Hardware
- **Symptom:** At 1 Mbit/s nominal / 5 Mbit/s data, both channels miss 0.1–0.3 % of frames (J4 roughly twice as many as J5), always the same frames on both, with FDCAN form errors (LEC=2) and hundreds of logged protocol errors per run. Frames that arrive are all correct. The generator's own receiver sees no errors.
- **Not the cause (tested):** classic 1 Mbit/s and CAN FD 1M/2M lose 0 frames on both channels (Jenkins #38, #41); FDCAN clock is exactly 80 MHz from the 8 MHz HSE (J-Link register read); J4 and J5 originally had no termination fitted (only the generator's, 62 Ω measured); Bogdan then reworked the termination toward the two bus ends (R30/R38, R31/R39 62 Ω, generator's removed; measured 2026-12-23: 123.2 Ω at each connector, 61.4 Ω with both connected), and the loss did not change; data sample point 75 % was worse than 81.25 %.
- **Still to check:**
  - [ ] Scope CANH, CANL and CANH − CANL at J4 during the 5 Mbit/s data phase (ringing, slow edges, noise).
  - [ ] Part numbers and CAN FD rating of the generator's transceivers and of U2 (U2 on #1 is a TJA1044GT/3, fine for 5 Mbit/s, see HW-014).
  - [ ] Twisted-pair cabling instead of flat ribbon, away from power and USB cables.
  - [ ] Clock accuracy of both boards' 8 MHz crystals.
- **Not reproduced (2026-12-22):** 10 of 10 SocketCAN runs of 30 s at 1M/5M and 100 % load lost 0 frames on J4 and J5 (Jenkins #82–#91). Cabling and firmware mode (gs_usb instead of CDC + HyperRAM capture) both changed since 2026-12-21, so the cause is still unproven.
- **Seen again, rarely (2026-12-23):** J4 lost the first frame of a run in 1 of 293 starts at 1M/5M (J5 none), after 9 of 57 with the receive settings Linux picked by itself. `can_suite.py` now sets the sample point (81.25 %) and the jump width.
- **Seen again in the CDC build (2026-12-23):** CAN capture to HyperRAM at 1M/5M and 50 % load missed 243 and 230 of about 200,000 frames (Jenkins #168, #169), with J4 1,395 / 1,221 and J5 532 / 582 bus errors. The frames were already missing before the HyperRAM write. The gs_usb build of the same commit lost 0 of 207,000 per channel at 100 % load (#170). So the firmware mode matters. Suspect, not tested: the CDC build uses nominal prescaler 5 and jump width 2 (`can_sniffer.c`), SocketCAN prescaler 1 with finer time quanta.
- **Cause (2026-12-23):** fast signal edges on the HyperRAM lines (IC3). At 1M/5M and 100 % load, with the HyperRAM written all the time, only the slew rate of the MCU pins was changed:

  | MCU pin speed | J4 missing of 103,493 | J5 missing | Bus errors J4 / J5 | Jenkins |
  | --- | --- | --- | --- | --- |
  | no HyperRAM writes | 0 | 0 | 0 / 0 | #173 |
  | 3 (fastest, CubeMX setting) | 3,826 | 634 | 7,700 / 932 | #174 |
  | 2 | 1,796 | 98 | 3,610 / 299 | #177 |
  | 1 | 36 | 0 | 84 / 0 | #175 |
  | 0 (slowest) | 0 | 0 | 0 / 0 | #176 |

  Reading does the same through the HyperRAM chip's own output drivers: with constant reads for 60 s, 1,473 / 227 bus errors at 34 Ω (#192) and 2 / 2 at 115 Ω (#201). The CDC build that lost 243 and 230 frames in #168 and #169 lost none with slow pins (#190).
- **What is left:** 5 minutes of constant reading at full load (3.8 GB, far more than in normal use) still cost 44 of 2,071,292 frames on J4 and none on J5 (#203); without HyperRAM use 0 (#204). Constant recording with a 3 s PC pause in every 10 s lost 0 of 4.13 million (#202).
- **Not known:** how the noise reaches CAN reception (supply, ground or crosstalk). FD2_CANRX and FD1_CANRX have no HyperRAM line within 0.6 mm on their own layer.
- **Workaround (firmware, default since 2026-12-23):** `BA2_HYPERRAM_PIN_SPEED` 0, `BA2_HYPERRAM_CLOCK_DIVIDER` 20 (13.2 MHz, the slow pins' limit), `BA2_HYPERRAM_DRIVE` 1 and `BA2_HYPERRAM_DQS_DELAY` 3. The strobe delay is needed: without it the weakest drivers gave wrong bits on DQ4 (#184), with it the full 16 MB test is clean (#198).
- **Fix for next revision:**
  - [ ] Series resistors (about 22–33 Ω) at the MCU for the HyperRAM clock, data, RWDS and chip select.
  - [ ] Check the return paths and decoupling of IC3 and of the MCU's VDD pins next to its HyperRAM pins.
  - [ ] Keep the CAN receive lines away from the HyperRAM lines on all layers.
- **Status:** Open, works with the firmware settings above.

### HW-017 — C43 behind D3 disturbs CAN FD after a pause

- **Board:** Rev B #1, J4 (CAN2). J5 (CAN1) has the same circuit with D4 and C45.
- **Found:** 2026-12-22, cause found 2026-12-23 with the BA1 generator_CAN and the `quiet_bus` test list
- **Source:** Hardware
- **Symptom:** With 1 Mbit/s nominal and 4 or 5 Mbit/s data rate, frames fail after a pause. After 25 ms J4 loses about half of them. From 30 ms on the generator sees bus errors itself, repeats almost every frame and goes bus-off. It also happens with BA2 unpowered. Up to 2 Mbit/s data rate, with 500 kbit/s nominal, or without long pauses there are no errors.
- **Cause (proven by removing it):** C43 (330 nF from the common pin of D3 to ground, with R36 470 kΩ in parallel). With C43 fitted, 9 of 18 generator settings had errors and J4 lost 171 of 400 frames after 25 ms pauses (Jenkins #106). With only C43 removed, all 18 settings and all 15 `quiet_bus` scenarios were clean, twice (Jenkins #107, #108).
- **Likely mechanism (not measured):** D3 (MMBZ27VCLT1G) is a common cathode part. C43 is charged from CANH through D3 and discharges through R36 during a pause. The next frame recharges it and that load distorts the signal.
- **Not the cause (tested):** BA2 firmware, the generator, the termination (see HW-016) and the type of U2 (HW-014).
- **Workaround on Rev B:** Remove C43 and leave its pads open. Do not bridge them: with a common cathode part, CANH and CANL would conduct to ground through D3. J4 then has little ESD protection, so use it on the bench only.
- **Fix for next revision:**
  - [ ] Replace D3, C43 and R36 with a bidirectional, low-capacitance ESD protection part made for CAN FD, common pin directly on ground.
  - [ ] Same for D4, C45 and R37 on CAN1 (to GND2). No errors were seen there without C43.
- **Status:** Open (C43 removed on #1, 2026-12-23)

### HW-018 — Frames missed right after a bus error

- **Board:** Rev B #1, J4 (FDCAN3) and J5 (FDCAN1)
- **Found:** 2026-12-23 with the BA1 generator_CAN, which destroys chosen frames on purpose (`disturb`) and sends them again
- **Source:** Hardware
- **Symptom:** BA2 sometimes misses the repeated frame, and at full load up to about 50 frames in a row on J4. Frames that arrive are correct. It depends on when the error starts within a bit. At 1M/5M, frames were lost when it started 50 to 250 ns later than the generator's normal moment. The worst run lost 59 frames on J4, and the worst on J5 lost 16, each with 3,486 destroyed frames. At the normal moment and 300 to 500 ns later, nothing was lost after an error (Jenkins #131–#156).
- **What the registers show (two bursts on J4):** the controller stays in receive state and collects 42 form errors in about 1 ms, where a destroyed frame normally costs 1. J5 collects such series of errors too.
- **Likely cause (not proven):** BA2 only listens (bus monitoring mode), so it can't send an error frame. After the error it seems to lose its place, takes parts of the running frames for new errors, and recovers only at a gap. This may be a property of the MCU's CAN controller and not of the board.
- **Not the cause (tested):** the generator's bit timing (old and new timing both lose frames at the bad moment).
- **Effect:** a log from a faulty bus can have gaps. The other nodes don't notice, so the frame isn't sent again for BA2.
- **To repeat it:** `HIL_CAN_SUITE=error_moments`, needs generator firmware with `disturb shift`. The losses are partly chance: with 280 destroyed frames per moment, only the one at 100 ns showed them (J4 lost 35, Jenkins #162). With more destroyed frames and mixed traffic it failed at 50 to 200 ns, on J4 and J5 (up to 5 frames lost per scenario, Jenkins #163). One pass doesn't prove a fix.
- **Still to check:**
  - [ ] Whether a firmware setting or a restart of the channel after a series of errors helps.
  - [ ] Whether it also happens in normal mode, with acknowledge.
- **Status:** Open (Bogdan, 2026-12-23: log it, no fix for now)

### HW-019 — Frames sent by J4 at 5 Mbit/s fail after a pause

- **Board:** Rev B #1, J4 (FDCAN3), C43 removed (HW-017)
- **Found:** 2026-12-25 with the Python package `ba2`
- **Source:** Hardware
- **Symptom:** At 1M/5M, J4 sent 50 frames of 64 bytes with a pause before each. Bus errors counted by BA2: 51 with 100 ms pauses (the same in a second run), 9 with 50 ms, 1 with 20 or 30 ms. The controller repeats the frame at once, so no frame was lost.
- **No errors with 100 ms pauses:** J5 sending at 1M/5M, J4 at 1M/2M, J4 without rate switch, and the BA1 generator at 1M/5M.
- **Cause:** open. It looks like HW-017, but C43 is out and the frames of the generator are clean.
- **Effect:** late frames and rising error counters at 1M/5M. `ba2 check` and the `can_tx` profile pass, because they send without pauses.
- **Seen with the playback (2026-12-26):** played from BA2's RAM at 1M/5M, the first frame of a file on J4 always has a bus error and comes 38 µs late. Perhaps J5 has it too: of 40 frames in 6 s that only J5 played, 23 started 10 to 64 µs late, although BA2 requested them in time.
- **Still to check:**
  - [ ] Bus errors of J5 in that case.
  - [ ] CANH and CANL at J4 with a scope, first frame after 100 ms pause.
  - [ ] 1M/4M, and J4 with the generator disconnected from the bus.
- **Status:** Open

## Design options

Intentional choices, not defects. Decide which option to keep for Rev C.

### HW-004 — Two 24 MHz source options on USB3300 XI

- **Board:** Rev B
- **Found:** 2026-11-27, Rev B pre-order review
- **Source:** Review
- **Not a defect:** Bogdan confirmed on 2026-11-28 that having both crystal Q1 and oscillator X1 (through R5) on USB3300 XI is a deliberate development option. Only one is fitted at a time.
- **Rev B build:** Oscillator X1 fitted, crystal Q1 not fitted. C5/C9 fitted as 33 pF (decision 2026-11-27).
- **Next revision:**
  - [ ] Once one source is confirmed working on Rev B, keep that one and remove the other footprint.
  - [ ] Give R5 a value, or remove it if the oscillator is dropped.
  - [ ] Make the schematic and BOM agree on C5/C9 (schematic 27 pF, BOM 33 pF) if the crystal is kept.
- **Status:** Design option (decision pending Rev B bring-up)

### HW-010 — CAN termination always fitted

- **Board:** Rev B
- **Found:** 2026-11-28, Rev B functional review
- **Source:** Review
- **Not a bug on a bench:** Both channels have a fixed 62 Ω + 62 Ω split termination (R30/R38 + C42, R31/R39 + C44). On a bus that already has two terminators, the analyzer adds a third (about 40 Ω total), which is below the 45 Ω ISO 11898-2 load.
- **Workaround on Rev B:** Unfit R30/R38 (CAN2) or R31/R39 (CAN1) when sniffing a terminated bus.
- **Next revision:**
  - [ ] Make termination switchable (jumper or MCU-controlled switch).
- **Status:** Design option

### HW-011 — ULPI DIR/NXT on analog-only PC2_C/PC3_C pads

- **Board:** Rev B, STM32H735ZGT6 (LQFP144)
- **Found:** 2026-11-28, Rev B functional review (checked against DS13312 Rev 2 and RM0468 Rev 2)
- **Source:** Review (datasheet)
- **Problem:** On LQFP144, ULPI DIR (pin 30) and NXT (pin 31) can only go to PC2_C/PC3_C. DS13312 lists these pins as type "ANA: Analog-only Input" with no alternate functions; OTG_HS_ULPI_DIR/NXT are listed only on the digital PC2/PC3 pads, which exist only on BGA packages. RM0468 §11 (Figure 77, "Analog inputs connected to ADC inputs") describes the Pxy_C to Pxy switch as a path for ADC analog inputs. ST gives no ULPI timing through the switch; for FMC it states "Using PC2_C I/O adds 4.5 ns" and, in another case, "adds 16.5 ns". The ULPI budget is about 6.2 ns (16.67 ns period, USB3300 output delay 5.0 ns max, MCU tSC 5.5 ns min).
- **Impact:** USB HS through the USB3300 runs outside ST's specification. It may work on some parts or at room temperature, and may not work at all. This may also explain why USB HS was never confirmed on earlier boards.
- **Workaround on Rev B:** Try HS, but treat USB FS (after the HW-001 rework) as the realistic interface.
- **Fix for next revision:**
  - [ ] Choose an MCU/package where ULPI DIR and NXT land on digital pads, or drop ULPI HS.
- **Status:** Open
