#ifndef CAN_PLAY_H
#define CAN_PLAY_H

/*
 * Playback of recorded CAN frames from the RAM of BA2, timed by BA2.
 * Guide: docs/BLF_PLAYBACK.md, PC side: python/ba2/playback.py.
 *
 * Way of a frame:
 *   USB interrupt  CAN_Play_PacketReceived() checks a packet of 6 records and
 *                  puts it into a small stage in the internal RAM.
 *   main loop      can_buffers.c copies blocks of 48 records to the HyperRAM
 *                  and back into a second stage, each with a checksum.
 *   TIM3 interrupt writes the next frames into transmit buffers of the FDCAN
 *                  ahead of time and requests each one at its microsecond.
 *                  Nothing in BA2 has a higher priority.
 *   main loop      CAN_Tx_PushSent() puts the sent frame into the capture
 *                  queue, where it looks like a received one.
 * While it plays, the PC refills the RAM. What goes wrong ends the playback
 * with a reason; nothing is left out silently.
 */

#include "can_capture_buffer.h"
#include "main.h"

#include <stdbool.h>
#include <stdint.h>

#define CAN_PLAY_MAGIC            0x50324142U  /* "BA2P", status and packets */
#define CAN_PLAY_PACKET_BYTES     512U
#define CAN_PLAY_PACKET_RECORDS   6U
#define CAN_PLAY_BLOCK_RECORDS    48U
#define CAN_PLAY_BLOCK_BYTES      (CAN_PLAY_BLOCK_RECORDS * 80U)

/* ---- from and for the PC, little endian ------------------------------- */

typedef struct
{
  uint64_t time_us;       /* start of the frame, from the start of the playback */
  CAN_SnifferFrame frame; /* timestamp unused; flags without TX and EVENT       */
} CAN_PlayRecord;

typedef struct
{
  uint32_t magic;
  uint32_t id;            /* of the playback, from CAN_PlayConfig               */
  uint32_t first;         /* number of the first record, a multiple of 6        */
  uint32_t sum;           /* rotate left by 1 and add, over all words behind */
  CAN_PlayRecord records[CAN_PLAY_PACKET_RECORDS]; /* zeros behind the last one */
  uint32_t reserved[4];
} CAN_PlayPacket;

typedef struct
{
  uint32_t id;            /* chosen by the PC, not 0                            */
  uint32_t total;         /* records, 0 = forget the loaded ones                */
  uint32_t channels;      /* bit 0 = J4, bit 1 = J5                             */
  uint32_t max_late_us;   /* a frame later than this ends the playback          */
} CAN_PlayConfig;

typedef enum
{
  CAN_PLAY_IDLE = 0,
  CAN_PLAY_LOADING,
  CAN_PLAY_READY,         /* waits for the start                                */
  CAN_PLAY_PLAYING,
  CAN_PLAY_STOPPING,      /* the last frames are still in the controller        */
  CAN_PLAY_ENDED          /* see the reason                                     */
} CAN_PlayState;

typedef enum
{
  CAN_PLAY_DONE = 0,      /* every frame was sent                               */
  CAN_PLAY_COMMAND,       /* stopped by the PC                                  */
  CAN_PLAY_UNDERRUN,      /* the PC did not refill the RAM in time              */
  CAN_PLAY_NOT_SENT,      /* no frame got out: nobody acknowledges              */
  CAN_PLAY_LATE,          /* the bus has no room for the frames                 */
  CAN_PLAY_BUS_OFF,
  CAN_PLAY_CLOSED,        /* channel closed, or USB lost                        */
  CAN_PLAY_DAMAGED,       /* checksum of a HyperRAM block                       */
  CAN_PLAY_BAD_PACKET,    /* packet missing or damaged, detail = its record     */
  CAN_PLAY_BAD_FRAME,     /* a record the channel can't send, detail = record   */
  CAN_PLAY_TOO_HOT,
  CAN_PLAY_SD_LOG,        /* the SD card log uses the same part of the HyperRAM */
  CAN_PLAY_RESTART        /* BA2 is about to restart                            */
} CAN_PlayReason;

typedef struct
{
  uint32_t sent;
  int32_t min_us;         /* real start on the bus less the wanted one          */
  int32_t max_us;
  uint32_t over_10us;     /* frames that were later than this                   */
  uint32_t over_100us;
  uint32_t release_max_us; /* latest request to the controller; the rest of a
                           * delay is the bus                                   */
  int64_t sum_us;
} CAN_PlayChannelStatus;

typedef struct
{
  uint32_t magic;
  uint16_t layout;        /* grows at the end only */
  uint16_t size;
  uint32_t id;
  uint8_t state;
  uint8_t reason;
  uint8_t channel;        /* of the reason, 0 = J4, 1 = J5, 255 = none          */
  uint8_t reserved;
  uint32_t detail;
  uint32_t total;
  uint32_t accepted;      /* records received from the PC                       */
  uint32_t limit;         /* BA2 has room up to this record                     */
  uint32_t least;         /* fewest records in the RAM while the PC refilled    */
  uint32_t reserved2;
  uint64_t start_us;      /* clock of the frame times                           */
  uint64_t now_us;
  CAN_PlayChannelStatus channels[2]; /* J4, J5                                  */
} CAN_PlayStatus;

_Static_assert(sizeof(CAN_PlayRecord) == 80U, "playback record ABI");
_Static_assert(sizeof(CAN_PlayPacket) == CAN_PLAY_PACKET_BYTES,
               "a packet fills a USB packet, so that many can go in one transfer");
_Static_assert(sizeof(CAN_PlayConfig) == 16U, "playback config ABI");
_Static_assert(sizeof(CAN_PlayStatus) == 120U, "playback status ABI");

#if BA2_CAN_PLAYBACK

/* ---- USB interrupt ----------------------------------------------------- */

/* False while another playback runs. It is ready to be loaded when the status
 * shows the new id. */
bool CAN_Play_Prepare(const CAN_PlayConfig *config);
/* False: not ready, or a channel is not open for sending. */
bool CAN_Play_Start(uint16_t id);
void CAN_Play_Stop(void);
void CAN_Play_GetStatus(CAN_PlayStatus *status);
/* The endpoint is closed: ends the playback. */
void CAN_Play_UsbClosed(void);
/* False: no room for another packet, CAN_Play_TakeHeld() tells when. */
bool CAN_Play_PacketReceived(const uint8_t *data, uint32_t length);

/* ---- main loop --------------------------------------------------------- */

void CAN_Play_Service(void);
/* True once: the endpoint that was held can take packets again. */
bool CAN_Play_TakeHeld(void);

/* For can_buffers.c: the next copy of CAN_PLAY_BLOCK_BYTES, if there is one. */
bool CAN_Play_CopyIn(uint32_t *block, const void **data);
void CAN_Play_CopyInDone(uint32_t sum);
bool CAN_Play_CopyOut(uint32_t *block, void **data, uint32_t *sum);
void CAN_Play_CopyOutDone(bool good);

/* For can_tx.c, channels as in can_sniffer.h. Around a frame of the PC while a
 * playback runs: false when a played frame is due soon. */
bool CAN_Play_BeginSend(uint8_t channel);
void CAN_Play_EndSend(uint8_t channel);
/* The controller has sent this many played frames. */
void CAN_Play_Acknowledged(uint8_t channel, uint32_t frames);
/* The oldest played frame that is not yet in the capture queue. */
const CAN_SnifferFrame *CAN_Play_Sent(uint8_t channel, uint16_t timestamp);
void CAN_Play_Release(uint8_t channel);
void CAN_Play_Closed(uint8_t channel, CAN_PlayReason reason);
/* The transmit buffers of the controller are empty now. */
void CAN_Play_Cleared(uint8_t channel);

#endif
#endif
