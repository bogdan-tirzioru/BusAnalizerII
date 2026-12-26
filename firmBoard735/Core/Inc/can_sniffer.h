#ifndef CAN_SNIFFER_H
#define CAN_SNIFFER_H

#include <stdbool.h>
#include <stdint.h>

#include "can_buffers.h"
#include "health.h"

#define CAN_SNIFFER_CHANNEL_1 1U
#define CAN_SNIFFER_CHANNEL_2 2U
#define CAN_SNIFFER_CHANNEL_COUNT 2U

void CAN_Sniffer_Init(void);
void CAN_Sniffer_Process(void);

uint32_t CAN_Sniffer_GetRxCount(void);
uint32_t CAN_Sniffer_GetErrorCount(void);
uint32_t CAN_Sniffer_GetChannelRxCount(uint8_t channel);
uint32_t CAN_Sniffer_GetChannelErrorCount(uint8_t channel);
uint32_t CAN_Sniffer_GetChannelBusErrorCount(uint8_t channel);
/* Everything about one channel, for the status. */
void CAN_Sniffer_GetHealth(uint8_t channel, Health_Channel *health);
/* Bus state and error counters as last seen. Any context. */
CAN_BusState CAN_Sniffer_GetBusState(uint8_t channel, uint8_t *tec,
                                     uint8_t *rec);
#if BA2_HYPERRAM_BUFFERS
/* Counts the starts of the channel, as in the event records. */
uint8_t CAN_Sniffer_GetStarts(uint8_t channel);
/* Frames lost in the controller or for lack of room in the queue. */
uint32_t CAN_Sniffer_GetLostFrames(uint8_t channel);
#endif
uint32_t CAN_Sniffer_GetBufferedCount(void);
uint32_t CAN_Sniffer_GetDroppedCount(void);
void CAN_Sniffer_DumpBufferedFrames(uint32_t count);
uint32_t CAN_Sniffer_GetFifoLostEvents(void);
uint32_t CAN_Sniffer_GetMaxFifoFill(void);
uint32_t CAN_Sniffer_GetChannelFifoLostEvents(uint8_t channel);
uint32_t CAN_Sniffer_GetChannelMaxFifoFill(uint8_t channel);
uint32_t CAN_Sniffer_GetSequenceErrors(void);
void CAN_Sniffer_StressConsume(void);
uint32_t CAN_Sniffer_GetConsumedCount(void);
uint64_t CAN_Sniffer_GetCaptureCycles(void);
uint32_t CAN_Sniffer_GetMeasuredFrames(void);

/*
 * Runtime control, used by the gs_usb (SocketCAN) host interface.
 * With BA2_CAN_HOST_CONTROLLED (main.h) CAN_Sniffer_Init() configures the
 * channels but does not start them; the host does, through these calls.
 */
bool CAN_Sniffer_IsChannelAvailable(uint8_t channel);
bool CAN_Sniffer_IsChannelStarted(uint8_t channel);
uint32_t CAN_Sniffer_GetKernelClockHz(void);
bool CAN_Sniffer_SetBitTimingChannel(uint8_t channel,
                                     uint32_t prop_seg,
                                     uint32_t phase_seg1,
                                     uint32_t phase_seg2,
                                     uint32_t sjw,
                                     uint32_t brp);
bool CAN_Sniffer_SetDataBitTimingChannel(uint8_t channel,
                                         uint32_t prop_seg,
                                         uint32_t phase_seg1,
                                         uint32_t phase_seg2,
                                         uint32_t sjw,
                                         uint32_t brp);
/* listen_only = false: acknowledge and send, needs BA2_ENABLE_CAN_TX. */
bool CAN_Sniffer_StartChannelHost(uint8_t channel, bool can_fd,
                                  bool listen_only);
void CAN_Sniffer_StopChannel(uint8_t channel);
void CAN_Sniffer_StopAll(void);
/* Starts all channels with the BA2_CAN_*_BITRATE bit rates (no PC). */
bool CAN_Sniffer_StartDefault(void);

/* Microseconds since power-up. TIM3 counts them and gives every received and
 * sent frame its 16-bit time stamp in hardware, at the start of the frame.
 * StartTime() comes once, before the first interrupt that uses GetTimeUs(). */
void CAN_Sniffer_StartTime(void);
uint64_t CAN_Sniffer_GetTimeUs(void);

/* Full time (low 32 bits) of a 16-bit time stamp: the last moment with these
 * bits that is not after `latest`. Right if it is at most 65 ms older. */
static inline uint32_t CAN_Sniffer_FullTime(uint16_t timestamp, uint32_t latest)
{
  return latest - (uint16_t)((uint16_t)latest - timestamp);
}
/* A frame record comes at most this long after the event record before it. */
#define CAN_SNIFFER_MARKER_US 20000U

/* Event records in the capture queue, see can_buffers.h. */
void CAN_Sniffer_FillEvent(CAN_EventRecord *event, uint32_t type,
                           uint8_t channel_flag);
bool CAN_Sniffer_PushEvent(uint32_t type, uint8_t channel_flag,
                           uint32_t psr, uint32_t ecr, uint32_t count);

#endif
