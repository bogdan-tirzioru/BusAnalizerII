#ifndef USBD_GS_WINUSB_H
#define USBD_GS_WINUSB_H

#include <stdint.h>

/*
 * Microsoft OS 2.0 descriptors: Windows 8.1 and later load WinUSB for BA2 by
 * themselves, without an .inf file. Windows finds the capability in the BOS
 * descriptor (it asks for one from bcdUSB 2.01 on) and then reads the
 * descriptor set with a vendor request to the device. Other systems ignore it.
 *
 * No other header is needed here, so hil/test_winusb_desc.py can build this
 * file on the PC and check every length and offset.
 */

/* bRequest of that vendor request. Not one of the gs_usb requests (0 to 11)
 * nor of GS_USB_BA2_... (0x60 on). */
#define GS_WINUSB_REQUEST            0x20U
#define GS_WINUSB_DESCRIPTOR_INDEX   0x07U   /* wIndex */

/* USB interfaces of the firmware: 2 = with the one for trigger recordings. */
const uint8_t *GS_WinUsb_Bos(uint8_t interfaces, uint16_t *length);
const uint8_t *GS_WinUsb_DescriptorSet(uint8_t interfaces, uint16_t *length);

#endif
