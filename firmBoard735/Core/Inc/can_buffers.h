#ifndef CAN_BUFFERS_H
#define CAN_BUFFERS_H

/*
 * HyperRAM buffers behind the SRAM capture queue (gs_usb build only).
 *
 * The 16 MiB are split into three parts, each used by one reader of the
 * SRAM queue:
 *   USB      6.0 MiB  FIFO. Used only while the PC does not take the frames
 *                     fast enough; normally they go from SRAM straight to USB.
 *   Trigger  6.0 MiB  Ring. Records all the time and stops some time after
 *                     the trigger, until it is armed again.
 *   SD card  3.9 MiB  FIFO in front of the microSD card (sd_logger.c).
 *                     A playback (can_play.h) uses the same part, so only one
 *                     of the two can run.
 *
 * All records are CAN_SnifferFrame (72 bytes). Records with
 * CAN_FRAME_FLAG_EVENT are not CAN frames but CAN_EventRecord; they are kept
 * in the recordings. gs_usb_app.c makes the error frames for the PC from them.
 *
 * What goes through the USB and the trigger part has a checksum. The SD card
 * part has none yet.
 */

#include "can_capture_buffer.h"
#include "main.h"

#include <stdbool.h>
#include <stdint.h>

#define CAN_BUFFERS_RESERVED_BYTES   4096U
#define CAN_BUFFERS_USB_RECORDS      87808U
#define CAN_BUFFERS_TRIGGER_RECORDS  87808U
/* A multiple of both the record size and the SD write size (7 x 72 x 8192). */
#define CAN_BUFFERS_SD_BYTES         4128768U
#define CAN_BUFFERS_SD_CHUNK_BYTES   8192U
/* Blocks of a playback that fit into the SD card part. */
#define CAN_BUFFERS_PLAY_BLOCKS      1075U

typedef enum
{
  CAN_EVENT_TIME = 1,       /* time marker, at least every 20 ms of traffic */
  CAN_EVENT_BUS_ERROR = 2,  /* protocol error seen by one CAN controller     */
  CAN_EVENT_FORCED = 3,     /* trigger asked for by the PC                    */
  CAN_EVENT_FILE = 4,       /* first record of a file on the SD card          */
  CAN_EVENT_STATE = 5,      /* bus state changed, or BA2 lost frames          */
  CAN_EVENT_DAMAGED = 6     /* recording only: this record was damaged in the
                             * HyperRAM and can't be shown                    */
} CAN_EventType;

/* Same size as CAN_SnifferFrame; id holds the type, flags has EVENT set. */
typedef struct
{
  uint32_t type;
  uint16_t timestamp;       /* low 16 bits of time_us                         */
  uint8_t version;
  uint8_t flags;
  uint64_t time_us;         /* since power-up                                 */
  uint32_t dropped;         /* frames lost in the SRAM queue so far           */
  uint32_t fifo_lost[2];    /* FDCAN FIFO overflows, [0] = J5, [1] = J4       */
  uint32_t psr;             /* bus error: FDCAN PSR (last error code)         */
  uint32_t ecr;             /* bus error: FDCAN ECR without CEL               */
  uint32_t count;           /* bus error: errors on this channel so far       */
  uint32_t nominal_bitrate; /* file: bit rates when BA2 set them itself       */
  uint32_t data_bitrate;
  /* From version 2 on, for both channels, [0] = J5, [1] = J4: */
  uint32_t lost[2];         /* frames lost before the queue since power-up, at
                             * least this many                                */
  uint8_t state[2];         /* CAN_BusState                                   */
  uint8_t starts[2];        /* counts the starts of the channel               */
  uint8_t tec;              /* error counters of the channel in flags         */
  uint8_t rec;
  uint8_t reserved[10];
} CAN_EventRecord;

typedef enum
{
  CAN_BUS_ACTIVE = 0,       /* numbers of Linux and gs_usb                    */
  CAN_BUS_WARNING = 1,
  CAN_BUS_PASSIVE = 2,
  CAN_BUS_OFF = 3,
  CAN_BUS_STOPPED = 4
} CAN_BusState;

typedef enum
{
  CAN_TRIGGER_OFF = 0,
  CAN_TRIGGER_ARMED = 1,     /* recording, waiting for the trigger */
  CAN_TRIGGER_TRIGGERED = 2, /* recording the time after it        */
  CAN_TRIGGER_DONE = 3       /* stopped, can be read               */
} CAN_TriggerState;

#define CAN_TRIGGER_ON_BUS_ERROR  (1U << 0)
#define CAN_TRIGGER_ON_ID         (1U << 1)

/* Sent by the PC (tools/ba2_capture.py arm). */
typedef struct
{
  uint32_t sources;         /* CAN_TRIGGER_ON_*                               */
  uint32_t id;
  uint32_t id_mask;
  uint32_t extended;        /* 1 = 29-bit ID                                  */
  uint32_t channels;        /* bit 0 = J4, bit 1 = J5                         */
  uint32_t post_ms;         /* time to record after the trigger               */
} CAN_TriggerConfig;

/* Read by the PC, also the source of the console line. */
typedef struct
{
  uint32_t magic;           /* "BA2B" */
  uint8_t version;
  uint8_t trigger_state;
  uint8_t trigger_cause;    /* CAN_TRIGGER_ON_*, 0 = forced                   */
  uint8_t trigger_channel;  /* 0 = J4, 1 = J5                                 */
  uint32_t trigger_records; /* records in the ring                            */
  uint32_t trigger_index;   /* record that fired the trigger, 0 = oldest      */
  uint32_t trigger_lost;
  uint32_t usb_used;        /* records waiting in HyperRAM                    */
  uint32_t usb_max;
  uint32_t usb_spilled;     /* records that went through HyperRAM             */
  uint32_t usb_lost;
  uint32_t sd_state;        /* SD_LoggerState                                 */
  uint32_t sd_used;         /* bytes waiting in HyperRAM                      */
  uint32_t sd_max;
  uint32_t sd_written_kib;
  uint32_t sd_lost;
  uint32_t dma_errors;
} CAN_BuffersStatus;

_Static_assert(sizeof(CAN_EventRecord) == sizeof(CAN_SnifferFrame),
               "event records must have the size of a frame record");
_Static_assert(sizeof(CAN_TriggerConfig) == 24U, "trigger config ABI");
_Static_assert(sizeof(CAN_BuffersStatus) == 60U, "buffer status ABI");

void CAN_Buffers_Init(void);

/* Moves data between SRAM and HyperRAM; never waits. Call in every pass. */
void CAN_Buffers_Service(void);
/* The last CAN_Buffers_Service() found a copy running and did nothing. */
bool CAN_Buffers_Waited(void);

/* Receives CAN, feeds USB and services the buffers. Also called from inside
 * the SD driver's wait loops, so a slow card does not stop reception. */
void CAN_Buffers_PollAll(void);

/* USB reader. Peek() also returns the event records. Time() is the full time of
 * the frame that Peek() has just returned. */
void CAN_Buffers_UsbStart(void);
void CAN_Buffers_UsbStop(void);
void CAN_Buffers_UsbFlush(void);
const CAN_SnifferFrame *CAN_Buffers_UsbPeek(void);
uint32_t CAN_Buffers_UsbTime(const CAN_SnifferFrame *frame);
/* Time of the last event record that the reader has passed. */
uint32_t CAN_Buffers_UsbMarker(void);
void CAN_Buffers_UsbRelease(void);
/* True when no record waits for the PC, neither in SRAM nor in HyperRAM. */
bool CAN_Buffers_UsbEmpty(void);
/* Frames of a channel ([0] = J5, [1] = J4) that were lost behind the queue, in
 * the order of the stream: true once the reader is at the gap. A damaged
 * block counts for both channels. */
bool CAN_Buffers_UsbTakeLoss(uint32_t lost[2]);
uint32_t CAN_Buffers_UsbLostFrames(uint8_t index);
/* Blocks with a wrong checksum and failures of the memory test. */
void CAN_Buffers_GetChecks(uint32_t *damaged, uint32_t *test_errors);

/* Called by can_sniffer.c for each record it puts into the SRAM queue. */
void CAN_Buffers_OnFrame(const CAN_SnifferFrame *frame, uint32_t sequence);
void CAN_Buffers_OnBusError(uint8_t channel_flag, uint32_t sequence);

/* Requests of the PC. Safe from the USB interrupt; applied in the main loop. */
void CAN_Buffers_RequestArm(const CAN_TriggerConfig *config);
void CAN_Buffers_RequestForce(void);
void CAN_Buffers_RequestDisarm(void);
/* Up to CAN_BUFFERS_READ_RECORDS records from index on. The answer goes out
 * through GS_USB_App_SendRecords() once it has been read. */
#define CAN_BUFFERS_READ_RECORDS     56U
bool CAN_Buffers_RequestRead(uint32_t index);
void CAN_Buffers_CancelRead(void);
void CAN_Buffers_GetStatus(CAN_BuffersStatus *status);

/* SD card reader. TakeChunk() gives a full 8 KiB chunk, or what there is with
 * partial = true; the chunk stays valid until ReleaseChunk(). */
void CAN_Buffers_SdStart(void);
void CAN_Buffers_SdStop(void);
const uint8_t *CAN_Buffers_SdTakeChunk(uint32_t *bytes, bool partial);
void CAN_Buffers_SdReleaseChunk(void);
bool CAN_Buffers_SdEmpty(void);
bool CAN_Buffers_SdActive(void);

/* A copy for the playback is on its way. */
bool CAN_Buffers_PlayCopyRunning(void);

/* One line per second. */
void CAN_Buffers_Log(void);

#endif
