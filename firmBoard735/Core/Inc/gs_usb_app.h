#ifndef GS_USB_APP_H
#define GS_USB_APP_H

/*
 * gs_usb (SocketCAN) host interface: moves captured CAN frames from the
 * shared SRAM capture queue to the USB IN endpoint and applies the host's
 * bit timing / mode requests in the main loop.
 * Used when BA2_USB_CLASS is BA2_USB_CLASS_GS_USB (main.h).
 *
 * gs_usb channel 0 = J4 (CAN2, FDCAN3), always present.
 * gs_usb channel 1 = J5 (CAN1, FDCAN1, isolated), only with BA2_ENABLE_CAN_ISO.
 * Linux names them canN in probe order (can0, can1 when only BA2 is plugged).
 */

#include "main.h"
#include "usbd_gs_usb.h"

#include <stdbool.h>
#include <stdint.h>

void GS_USB_App_Init(void);
void GS_USB_App_Task(void);
bool GS_USB_App_IsConfigured(void);
/* Once a second: does the PC still talk to BA2 and collect its frames? */
void GS_USB_App_Supervise(void);
uint32_t GS_USB_App_Restarts(void);
/* Over and over after a fault, when the main loop doesn't run any more: tells
 * each open channel that no frames will come. */
void GS_USB_App_StoppedPoll(void);
/* Answers a pending GS_USB_BA2_READ request (can_buffers.c). */
void GS_USB_App_SendRecords(uint8_t *data, uint32_t bytes);

/* Called from the USB class (interrupt context). */
uint8_t GS_USB_App_ChannelCount(void);
void GS_USB_App_GetState(uint8_t channel, GS_USB_DeviceState *state);
bool GS_USB_App_QueueControl(uint8_t request, uint8_t channel,
                             const uint8_t *data, uint16_t length);
void GS_USB_App_RequestStopAll(void);
#if BA2_CAN_TX
/* A frame of the PC. False: no room now, offer it again later. */
bool GS_USB_App_FrameReceived(const uint8_t *data, uint32_t length);
#endif

#endif
