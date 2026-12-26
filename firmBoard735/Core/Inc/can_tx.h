#ifndef CAN_TX_H
#define CAN_TX_H

/*
 * Sending CAN frames for the PC (gs_usb build with BA2_ENABLE_CAN_TX).
 *
 * Way of a frame, per channel and always in the order of the PC:
 *   USB interrupt  CAN_Tx_Submit() puts it into a ring of 16.
 *   main loop      CAN_Tx_Service() copies it to one of the 6 transmit
 *                  buffers of the FDCAN.
 *   FDCAN          repeats it until another node acknowledges it, then writes
 *                  a transmit event with the time stamp.
 *   main loop      CAN_Tx_PushSent() puts the sent frame into the capture
 *                  queue, between the received frames, with CAN_FRAME_FLAG_TX.
 *   USB            When the PC's reader reaches that record, the PC gets the
 *                  echo of its frame. Only then is the place in the ring free.
 * So an echo always means "was on the bus". A frame that can't be sent gets no
 * echo and is counted as rejected.
 *
 * Channels are numbered CAN_SNIFFER_CHANNEL_1 (J5) and _2 (J4).
 */

#include "can_capture_buffer.h"
#include "main.h"

#include <stdbool.h>
#include <stdint.h>

/* Message RAM left behind the 64 receive elements of a channel: 128 words.
 * A transmit buffer takes 18 words and its event 2. */
#define CAN_TX_HW_ELEMENTS   6U
/* Linux has at most 10 frames per channel on their way. Power of two. */
#define CAN_TX_RING_SIZE     16U
/* Written with the frame and read back in its transmit event: who sent it.
 * can_play.c sends in the same way, but writes the buffers itself. */
#define CAN_TX_MARKER_PC     0U
#define CAN_TX_MARKER_PLAYED 1U
/* Wait after a bus-off before the channel joins the bus again. */
#define CAN_TX_BUSOFF_MS     100U

typedef struct
{
  uint32_t sent;       /* acknowledged on the bus                       */
  uint32_t rejected;   /* from the PC, but can't be sent                */
  uint32_t bus_off;    /* times the controller left the bus             */
  uint32_t waiting;    /* accepted and not yet on the bus               */
} CAN_TxStats;

typedef struct
{
  uint32_t echo_id;
  uint32_t time_us;    /* start of the frame on the bus */
  CAN_SnifferFrame frame;
} CAN_TxEcho;

/* ---- USB interrupt (or interrupts disabled) ---------------------------- */

/* The PC started or stopped the channel. Frames submitted from now on belong
 * to the new session, older ones are dropped. Returns its number. */
uint32_t CAN_Tx_NewSession(uint8_t channel);
/* False when the ring is full: offer the frame again later. */
bool CAN_Tx_Submit(uint8_t channel, const CAN_SnifferFrame *frame,
                   uint32_t echo_id);

/* ---- main loop --------------------------------------------------------- */

/* The start or stop with this session number has been carried out. */
void CAN_Tx_SetSession(uint8_t channel, uint32_t session);

/* Around HAL_FDCAN_Start() and HAL_FDCAN_Stop(), called by can_sniffer.c. */
bool CAN_Tx_Prepare(FDCAN_HandleTypeDef *hfdcan);
void CAN_Tx_Started(uint8_t channel, FDCAN_HandleTypeDef *hfdcan);
void CAN_Tx_Stopping(uint8_t channel);
void CAN_Tx_Stopped(uint8_t channel);

void CAN_Tx_Service(uint8_t channel);

/* Sent frames that are not in the capture queue yet. */
uint32_t CAN_Tx_SentWaiting(uint8_t channel);
/* Move up to max of them there; with before != NULL only those that started
 * before that time stamp. */
void CAN_Tx_PushSent(uint8_t channel, uint32_t max, const uint16_t *before);

/* The PC's reader is at this record, which has CAN_FRAME_FLAG_TX. */
void CAN_Tx_MarkerReached(const CAN_SnifferFrame *marker);
/* No record is waiting for the PC. Echoes still open have lost theirs (queue
 * full), so they are due now. Returns true if there are any. */
bool CAN_Tx_StreamEmpty(void);
/* Oldest echo that is due, or NULL. Release it once it is on its way. */
const CAN_TxEcho *CAN_Tx_PeekEcho(void);
void CAN_Tx_ReleaseEcho(const CAN_TxEcho *echo);

/* ---- for can_play.c ----------------------------------------------------- */

/* Interrupt of the playback. */
void CAN_Tx_TakeEvents(uint8_t channel);
/* Frames of the PC in the controller. Any context. */
uint32_t CAN_Tx_InController(uint8_t channel);
/* NULL while the channel can't send. Any context. */
FDCAN_HandleTypeDef *CAN_Tx_Controller(uint8_t channel);
/* Main loop: empty the transmit buffers of a channel that gets nothing out. */
void CAN_Tx_Restart(uint8_t channel);

void CAN_Tx_CountRejected(uint8_t channel);
void CAN_Tx_GetStats(uint8_t channel, CAN_TxStats *stats);

#endif
