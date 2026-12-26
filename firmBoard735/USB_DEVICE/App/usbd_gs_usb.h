#ifndef USBD_GS_USB_H_
#define USBD_GS_USB_H_

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include "usbd_def.h"

#include <stdint.h>

#define GS_USB_IN_EP                         0x81U
#define GS_USB_OUT_EP                        0x01U
#define GS_USB_RECORDS_EP                    0x82U  /* interface 1 */
#define GS_USB_PLAY_EP                       0x02U  /* interface 1 */
#define GS_USB_INTERFACES                    (BA2_HYPERRAM_BUFFERS ? 2U : 1U)
#define GS_USB_FS_MAX_PACKET_SIZE            64U
#define GS_USB_HS_MAX_PACKET_SIZE            512U
#define GS_USB_HOST_FRAME_HEADER_SIZE        12U
#define GS_USB_CLASSIC_HOST_FRAME_SIZE       20U
#define GS_USB_FD_HOST_FRAME_SIZE            76U
#define GS_USB_HOST_FRAME_SIZE               GS_USB_FD_HOST_FRAME_SIZE
/* Behind the data when the PC has asked for it: when the frame started on the
 * bus, in us. Without HyperRAM the records don't carry the full time. */
#define GS_USB_FRAME_TIMES                   BA2_HYPERRAM_BUFFERS
#define GS_USB_FRAME_TIME_SIZE               4U

enum
{
  GS_USB_BREQ_HOST_FORMAT = 0U,
  GS_USB_BREQ_BITTIMING = 1U,
  GS_USB_BREQ_MODE = 2U,
  GS_USB_BREQ_BERR = 3U,
  GS_USB_BREQ_BT_CONST = 4U,
  GS_USB_BREQ_DEVICE_CONFIG = 5U,
  GS_USB_BREQ_TIMESTAMP = 6U,
  GS_USB_BREQ_IDENTIFY = 7U,
  GS_USB_BREQ_GET_USER_ID = 8U,
  GS_USB_BREQ_SET_USER_ID = 9U,
  GS_USB_BREQ_DATA_BITTIMING = 10U,
  GS_USB_BREQ_BT_CONST_EXT = 11U,
  GS_USB_BREQ_GET_STATE = 14U
};

/*
 * BA2 requests for the HyperRAM buffers (can_buffers.h), used by
 * tools/ba2_capture.py. Vendor requests to the device, not the interface, so
 * they work while the Linux gs_usb driver owns the interface.
 */
enum
{
  GS_USB_BA2_STATUS = 0x60U,  /* IN,  CAN_BuffersStatus                       */
  GS_USB_BA2_ARM = 0x61U,     /* OUT, CAN_TriggerConfig                       */
  GS_USB_BA2_FORCE = 0x62U,   /* OUT, no data                                 */
  GS_USB_BA2_READ = 0x63U,    /* OUT, no data; up to 56 records from record
                               * wValue | wIndex << 16 on come on 0x82       */
  GS_USB_BA2_DISARM = 0x64U,  /* OUT, no data                                 */
  /* Version, status and restart (health.h). They work in every gs_usb build and
   * do not disturb the reading of a recording. */
  GS_USB_BA2_VERSION = 0x65U, /* IN,  Health_Version                          */
  GS_USB_BA2_HEALTH = 0x66U,  /* IN,  Health_Status                           */
  GS_USB_BA2_ERRORS = 0x67U,  /* IN,  FaultLog_Entry[], newest first, from
                               * wValue on                                    */
  GS_USB_BA2_RESTART = 0x68U, /* OUT, no data, wValue = GS_USB_RESTART_KEY    */
  GS_USB_BA2_TIME = 0x69U,    /* OUT, Clock_Setting                           */
  /* Playback (can_play.h). The records come on GS_USB_PLAY_EP. */
  GS_USB_BA2_PLAY_STATUS = 0x6AU,  /* IN,  CAN_PlayStatus                     */
  GS_USB_BA2_PLAY_PREPARE = 0x6BU, /* OUT, CAN_PlayConfig                     */
  GS_USB_BA2_PLAY_START = 0x6CU,   /* OUT, no data, wValue = low half of the
                                    * id; refused when it can't start         */
  GS_USB_BA2_PLAY_STOP = 0x6DU     /* OUT, no data                            */
};
#define GS_USB_RESTART_KEY           0xBA20U
#define GS_USB_ERRORS_AT_ONCE        8U

enum
{
  GS_CAN_MODE_RESET = 0U,
  GS_CAN_MODE_START = 1U
};

#define GS_CAN_MODE_LISTEN_ONLY      (1UL << 0)
/* Loop back, triple sampling, one-shot. */
#define GS_CAN_MODE_UNSUPPORTED      ((1UL << 1) | (1UL << 2) | (1UL << 3))
#define GS_CAN_MODE_HW_TIMESTAMP     (1UL << 4)
#define GS_CAN_MODE_FD               (1UL << 8)
#define GS_CAN_MODE_BERR_REPORTING   (1UL << 12)

#define GS_CAN_FEATURE_LISTEN_ONLY   (1UL << 0)
#define GS_CAN_FEATURE_HW_TIMESTAMP  (1UL << 4)
#define GS_CAN_FEATURE_FD            (1UL << 8)
#define GS_CAN_FEATURE_BT_CONST_EXT  (1UL << 10)
#define GS_CAN_FEATURE_BERR_REPORTING (1UL << 12)
#define GS_CAN_FEATURE_GET_STATE     (1UL << 13)

#define GS_CAN_FLAG_OVERFLOW         (1U << 0)
#define GS_CAN_FLAG_FD               (1U << 1)
#define GS_CAN_FLAG_BRS              (1U << 2)
#define GS_CAN_FLAG_ESI              (1U << 3)

#define GS_HOST_FRAME_ECHO_ID_RX     0xFFFFFFFFUL

#define GS_CAN_EFF_FLAG              0x80000000UL
#define GS_CAN_RTR_FLAG              0x40000000UL
#define GS_CAN_ERR_FLAG              0x20000000UL
#define GS_CAN_EFF_MASK              0x1FFFFFFFUL
#define GS_CAN_SFF_MASK              0x000007FFUL

/* Error frames, as in linux/can/error.h: what is in the ID ... */
#define GS_CAN_ERR_CRTL              0x00000004UL  /* controller, data[1]      */
#define GS_CAN_ERR_PROT              0x00000008UL  /* protocol, data[2], [3]   */
#define GS_CAN_ERR_ACK               0x00000020UL
#define GS_CAN_ERR_BUSOFF            0x00000040UL
#define GS_CAN_ERR_BUSERROR          0x00000080UL
#define GS_CAN_ERR_RESTARTED         0x00000100UL
#define GS_CAN_ERR_CNT               0x00000200UL  /* TEC, REC in data[6], [7] */
#define GS_CAN_ERR_DLC               8U
/* BA2 only: data[0] of a bus-off frame when BA2 stopped after a fault. */
#define GS_CAN_ERR_BA2_STOPPED       0xBAU
/* ... data[1] ... */
#define GS_CAN_ERR_RX_WARNING        0x04U
#define GS_CAN_ERR_TX_WARNING        0x08U
#define GS_CAN_ERR_RX_PASSIVE        0x10U
#define GS_CAN_ERR_TX_PASSIVE        0x20U
#define GS_CAN_ERR_ACTIVE            0x40U
/* ... data[2] ... */
#define GS_CAN_ERR_FORM              0x02U
#define GS_CAN_ERR_STUFF             0x04U
#define GS_CAN_ERR_BIT0              0x08U
#define GS_CAN_ERR_BIT1              0x10U
#define GS_CAN_ERR_TX                0x80U
/* ... data[3] */
#define GS_CAN_ERR_CRC_SEQUENCE      0x08U
#define GS_CAN_ERR_ACK_SLOT          0x19U

#if defined(__GNUC__)
#define GS_USB_PACKED __attribute__((packed))
#else
#define GS_USB_PACKED
#endif

typedef struct GS_USB_PACKED
{
  uint32_t byte_order;
} GS_USB_HostConfig;

typedef struct GS_USB_PACKED
{
  uint8_t reserved[3];
  uint8_t icount;
  uint32_t sw_version;
  uint32_t hw_version;
} GS_USB_DeviceConfig;

typedef struct GS_USB_PACKED
{
  uint32_t prop_seg;
  uint32_t phase_seg1;
  uint32_t phase_seg2;
  uint32_t sjw;
  uint32_t brp;
} GS_USB_BitTiming;

typedef struct GS_USB_PACKED
{
  uint32_t state;             /* CAN_BusState */
  uint32_t rxerr;
  uint32_t txerr;
} GS_USB_DeviceState;

typedef struct GS_USB_PACKED
{
  uint32_t mode;
  uint32_t flags;
} GS_USB_Mode;

typedef struct GS_USB_PACKED
{
  uint32_t feature;
  uint32_t fclk_can;
  uint32_t tseg1_min;
  uint32_t tseg1_max;
  uint32_t tseg2_min;
  uint32_t tseg2_max;
  uint32_t sjw_max;
  uint32_t brp_min;
  uint32_t brp_max;
  uint32_t brp_inc;
} GS_USB_BitTimingConst;

typedef struct GS_USB_PACKED
{
  uint32_t feature;
  uint32_t fclk_can;
  uint32_t tseg1_min;
  uint32_t tseg1_max;
  uint32_t tseg2_min;
  uint32_t tseg2_max;
  uint32_t sjw_max;
  uint32_t brp_min;
  uint32_t brp_max;
  uint32_t brp_inc;
  uint32_t dtseg1_min;
  uint32_t dtseg1_max;
  uint32_t dtseg2_min;
  uint32_t dtseg2_max;
  uint32_t dsjw_max;
  uint32_t dbrp_min;
  uint32_t dbrp_max;
  uint32_t dbrp_inc;
} GS_USB_BitTimingConstExtended;

typedef struct GS_USB_PACKED
{
  uint32_t echo_id;
  uint32_t can_id;
  uint8_t can_dlc;
  uint8_t channel;
  uint8_t flags;
  uint8_t reserved;
  uint8_t data[64];
} GS_USB_HostFrame;

/* Room for the frame time behind the longest frame. */
typedef struct GS_USB_PACKED
{
  GS_USB_HostFrame frame;
  uint32_t time_us;
} GS_USB_TimedHostFrame;

extern USBD_ClassTypeDef USBD_GS_USB;

uint8_t USBD_GS_USB_Transmit(USBD_HandleTypeDef *pdev,
                             uint8_t *buffer,
                             uint32_t length);
/* Trigger recording for ba2_capture.py. Call with interrupts disabled. */
uint8_t USBD_GS_USB_SendRecords(USBD_HandleTypeDef *pdev,
                                uint8_t *buffer,
                                uint32_t length);
uint8_t USBD_GS_USB_TxSlotsAvailable(USBD_HandleTypeDef *pdev);
/* Counts the frames that the PC has taken. */
uint32_t USBD_GS_USB_Completed(void);
/* In usbd_conf.c. The PC asks again every few microseconds while BA2 can't take
 * its data. HAL switches on an interrupt for each of these questions, does
 * nothing in it, and so the main loop stood still. After a USB reset. */
void USBD_LL_NoNakInterrupts(USBD_HandleTypeDef *pdev);
/* Main loop: there is room again for packets of a playback. */
void USBD_GS_USB_PlayRoom(USBD_HandleTypeDef *pdev);
/* Main loop: take the frame of the PC that found no room before. Until then
 * the endpoint takes no more, so the PC has to wait. */
void USBD_GS_USB_RetryOut(USBD_HandleTypeDef *pdev);

#ifdef __cplusplus
}
#endif

#endif
