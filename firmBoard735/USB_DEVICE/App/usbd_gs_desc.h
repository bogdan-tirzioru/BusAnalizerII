#ifndef USBD_GS_DESC_H
#define USBD_GS_DESC_H

#include "usbd_def.h"

/*
 * USB identity for the gs_usb (SocketCAN) class. Starts from the CubeMX
 * HS_Desc (usbd_desc.c, left as generated) and replaces the device
 * descriptor, the product/manufacturer strings and the BOS descriptor, so
 * CubeMX regeneration cannot undo it. Serial number stays the MCU UID string from HS_Desc.
 */
extern USBD_DescriptorsTypeDef GS_USB_Desc;

void GS_USB_Desc_Init(void);

#endif
