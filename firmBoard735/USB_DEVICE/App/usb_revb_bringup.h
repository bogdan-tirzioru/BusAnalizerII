/*
 * BA2 Rev B USB HS bring-up test (USB3300 ULPI PHY).
 *
 * Build switch: define BA2_USB_BRINGUP_TEST=1 (project symbol) to enable.
 * With the switch off this header declares nothing and the module compiles
 * to an empty object, so the normal firmware is unchanged.
 *
 * Every result is one UART line starting with "BRINGUP ", so the host
 * script (revb_usb_coldstart.py) can parse a cold-start run:
 *
 *   BRINGUP <stage> <PASS|FAIL|INFO|SKIP> key=value ...
 *   BRINGUP SUMMARY <PASS|FAIL> clk=.. rst=.. ulpi=.. enum=..
 */
#ifndef USB_REVB_BRINGUP_H
#define USB_REVB_BRINGUP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#ifndef BA2_USB_BRINGUP_TEST
#define BA2_USB_BRINGUP_TEST 0
#endif

#if BA2_USB_BRINGUP_TEST

/*
 * Stages 1 and 2: oscillator enable, 60 MHz CLKOUT measurement and PHY
 * reset timing. Call before USBD_Init(), in place of the Rev A
 * USB_ExternalPhyReset(). Leaves PA5 as a plain input and PC0 (STP) driven
 * high; HAL_PCD_MspInit() later returns both to the ULPI alternate function.
 */
void BA2_UsbBringup_PrePhy(void);

/*
 * Stage 3: ULPI register reads and scratch-register walking-ones test.
 * Call after USBD_Init() (core is in ULPI mode and soft-disconnected) and
 * before USBD_Start().
 */
void BA2_UsbBringup_Ulpi(void);

/*
 * Stage 4 (device side): call after USBD_Start(). Waits up to
 * BA2_BRINGUP_ENUM_WAIT_MS for SET_CONFIGURATION, reports the time and the
 * negotiated speed, then prints the summary line. CDC echo itself is done
 * by the existing echo in usbd_cdc_if.c and checked by the host script.
 */
void BA2_UsbBringup_PostStart(void);

#endif /* BA2_USB_BRINGUP_TEST */

#ifdef __cplusplus
}
#endif

#endif /* USB_REVB_BRINGUP_H */
