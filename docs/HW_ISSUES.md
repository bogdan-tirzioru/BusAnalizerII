# BusAnalyzer II — Hardware Issues Log

Problems found on built or reviewed boards, to be fixed in the next hardware revision.
Add new issues at the end of the table and give each one the next ID.

**Revision scope:** The current revisions cover function and performance only. ESD protection and EMC are out of scope and are tracked here as `Deferred` for a later revision (Bogdan, 2026-11-28).

**Status values:** `Open` (fix not yet in the design), `Fixed in design` (corrected in schematic/layout, not yet built), `Verified` (fix confirmed on a built board), `Design option` (intentional, not a defect; decision pending), `Deferred` (out of scope for the current revision), `Won't fix`.

**Source values:** `Hardware` (seen on a real board), `Review` (found in a design review, not yet confirmed on hardware).

## Summary

| ID | Rev found | Area | Title | Source | Status | Fix in |
|----|-----------|------|-------|--------|--------|--------|
| HW-001 | Rev B | MCU power / USB FS | VDD33USB (pin 91) and VDD50USB (pin 90) unconnected | Hardware | Open | Rev C |
| HW-002 | Rev B | CAN1 isolation | CAN1 isolation barrier bridged by planes and traces | Review, confirmed by designer | Open | Rev C |
| HW-003 | Rev B | USB test access | Too few test pads in the USB block | Review | Open | Rev C |
| HW-005 | Rev B | USB ESD / EMC | No USB ESD protection | Review | Deferred | Later revision |
| HW-004 | Rev B | USB3300 clock | Two 24 MHz source options (Q1 crystal and X1 oscillator) on PHY XI | Review | Design option | Rev C |

## Details

### HW-001 — VDD33USB (pin 91) and VDD50USB (pin 90) unconnected

- **Board:** Rev B, STM32H735ZG (LQFP144)
- **Found:** 2026-11-27
- **Source:** Hardware / design check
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

### HW-003 — Too few test pads in the USB block

- **Board:** Rev B
- **Found:** 2026-11-27, Rev B pre-order review (not confirmed on hardware)
- **Source:** Review
- **Problem:** Only one test pad in the USB block.
- **Impact:** Bring-up and debugging of the USB3300 is harder.
- **Fix for next revision:**
  - [ ] Add test pads for USB3300 RESET, 24 MHz clock, 60 MHz ULPI CLKOUT, PHY supplies and VBUS.
- **Status:** Open (reported)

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

### HW-005 — No USB ESD protection

- **Board:** Rev B
- **Found:** 2026-11-27, Rev B pre-order review (split out of HW-003 on 2026-11-28)
- **Source:** Review
- **Problem:** No ESD protection on the USB lines.
- **Scope:** ESD and EMC are out of scope for the current revisions, which cover function and performance only (Bogdan, 2026-11-28).
- **Fix for a later revision:**
  - [ ] Add a low-capacitance USB ESD array at the connector(s).
- **Status:** Deferred
