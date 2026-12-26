/*
 * gs_usb (candleLight-compatible) USB device class for the Linux mainline
 * gs_usb driver, so the board shows up as SocketCAN interfaces.
 * Ported from BA1 BusAnalizer/USB_test (usbd_bulk.c). BA2 changes:
 * - channel count and FDCAN clock come from gs_usb_app / can_sniffer;
 * - bit timing, mode and stop requests are queued to the main loop
 *   (gs_usb_app.c) instead of reconfiguring FDCAN in the USB interrupt.
 */
#include "usbd_gs_usb.h"

#include "ba2_clock.h"
#include "can_buffers.h"
#include "can_play.h"
#include "can_sniffer.h"
#include "main.h"
#include "gs_usb_app.h"
#include "health.h"
#include "gs_usb_stats.h"
#include "usbd_gs_winusb.h"
#include "usbd_core.h"
#include "usbd_ctlreq.h"
#include "usbd_ioreq.h"

#include <stddef.h>
#include <string.h>

#define GS_USB_CTRL_BUFFER_SIZE 72U
#define GS_USB_DIR_IN           0x80U
#define GS_USB_FEATURES \
    (GS_CAN_FEATURE_LISTEN_ONLY | GS_CAN_FEATURE_FD | \
     GS_CAN_FEATURE_BT_CONST_EXT | \
     GS_CAN_FEATURE_GET_STATE | \
     (BA2_HYPERRAM_BUFFERS ? GS_CAN_FEATURE_BERR_REPORTING : 0UL) | \
     (GS_USB_FRAME_TIMES ? GS_CAN_FEATURE_HW_TIMESTAMP : 0UL))
/* bMaxPower in 2 mA. Sending, the transceiver of J5 alone takes 150 to 200 mA
 * (ADM3055E at 5 Mbit/s). */
#if BA2_CAN_TX
#define GS_USB_MAX_POWER        0xFAU
#else
#define GS_USB_MAX_POWER        0x32U
#endif

typedef struct
{
  uint8_t *tx_buffer;
  uint32_t tx_length;
  uint8_t *tx_pending_buffer;
  uint32_t tx_pending_length;
  volatile uint8_t tx_busy;
  volatile uint8_t tx_pending;
  volatile uint8_t records_busy;
  uint8_t pending_request;
  uint8_t pending_channel;
  uint8_t pending_valid;
  uint16_t pending_length;
#if BA2_CAN_TX
  volatile uint32_t held_length;   /* frame waits in gs_rx_buffer, 0 = none */
#endif
} USBD_GS_USB_HandleTypeDef;

static uint8_t USBD_GS_USB_Init(USBD_HandleTypeDef *pdev, uint8_t cfgidx);
static uint8_t USBD_GS_USB_DeInit(USBD_HandleTypeDef *pdev, uint8_t cfgidx);
static uint8_t USBD_GS_USB_Setup(USBD_HandleTypeDef *pdev,
                                 USBD_SetupReqTypedef *req);
static uint8_t USBD_GS_USB_EP0_RxReady(USBD_HandleTypeDef *pdev);
static uint8_t USBD_GS_USB_DataIn(USBD_HandleTypeDef *pdev, uint8_t epnum);
static uint8_t USBD_GS_USB_DataOut(USBD_HandleTypeDef *pdev, uint8_t epnum);
static uint8_t *USBD_GS_USB_GetHSCfgDesc(uint16_t *length);
static uint8_t *USBD_GS_USB_GetFSCfgDesc(uint16_t *length);
static uint8_t *USBD_GS_USB_GetOtherSpeedCfgDesc(uint16_t *length);
static uint8_t *USBD_GS_USB_GetDeviceQualifierDesc(uint16_t *length);

static USBD_GS_USB_HandleTypeDef gs_handle;
__ALIGN_BEGIN static uint8_t gs_rx_buffer[GS_USB_HS_MAX_PACKET_SIZE] __ALIGN_END;
#if BA2_CAN_PLAYBACK
__ALIGN_BEGIN static uint8_t play_buffer[GS_USB_HS_MAX_PACKET_SIZE]
    __attribute__((section(".dtcm_scratch"))) __ALIGN_END;
static CAN_PlayStatus play_status;
#endif
__ALIGN_BEGIN static uint8_t gs_ctrl_buffer[GS_USB_CTRL_BUFFER_SIZE] __ALIGN_END;
/* Answers of health.c, too large for the stack of an interrupt. */
__ALIGN_BEGIN static union
{
  Health_Version version;
  Health_Status status;
  FaultLog_Entry errors[GS_USB_ERRORS_AT_ONCE];
} health_answer __ALIGN_END;
static volatile uint32_t completed;

_Static_assert(sizeof(GS_USB_DeviceConfig) == 12U,
               "gs_usb device config ABI mismatch");
_Static_assert(sizeof(GS_USB_BitTiming) == 20U,
               "gs_usb bit timing ABI mismatch");
_Static_assert(sizeof(GS_USB_BitTimingConst) == 40U,
               "gs_usb bit timing constants ABI mismatch");
_Static_assert(sizeof(GS_USB_BitTimingConstExtended) == 72U,
               "gs_usb extended bit timing constants ABI mismatch");
_Static_assert(sizeof(GS_USB_HostFrame) == GS_USB_FD_HOST_FRAME_SIZE,
               "gs_usb CAN FD frame ABI mismatch");
_Static_assert(sizeof(GS_USB_TimedHostFrame) ==
                   (GS_USB_FD_HOST_FRAME_SIZE + GS_USB_FRAME_TIME_SIZE),
               "gs_usb CAN FD frame with time ABI mismatch");

USBD_ClassTypeDef USBD_GS_USB =
{
  USBD_GS_USB_Init,
  USBD_GS_USB_DeInit,
  USBD_GS_USB_Setup,
  NULL,
  USBD_GS_USB_EP0_RxReady,
  USBD_GS_USB_DataIn,
  USBD_GS_USB_DataOut,
  NULL,
  NULL,
  NULL,
  USBD_GS_USB_GetHSCfgDesc,
  USBD_GS_USB_GetFSCfgDesc,
  USBD_GS_USB_GetOtherSpeedCfgDesc,
  USBD_GS_USB_GetDeviceQualifierDesc,
#if (USBD_SUPPORT_USER_STRING_DESC == 1U)
  NULL,
#endif
};

/* A second interface carries the trigger recording to the PC and the frames of
 * a playback to BA2. The Linux gs_usb driver takes interface 0 only, so
 * ba2_capture.py and python/ba2 can use it. */
#if BA2_CAN_PLAYBACK
#define GS_USB_CFG_DESC_SIZE    55U
#define GS_USB_RECORDS_DESC(max_packet) , \
  0x09U, USB_DESC_TYPE_INTERFACE, 0x01U, 0x00U, \
  0x02U, 0xFFU, 0x00U, 0x00U, 0x00U, \
  0x07U, USB_DESC_TYPE_ENDPOINT, GS_USB_RECORDS_EP, 0x02U, \
  LOBYTE(max_packet), HIBYTE(max_packet), 0x00U, \
  0x07U, USB_DESC_TYPE_ENDPOINT, GS_USB_PLAY_EP, 0x02U, \
  LOBYTE(max_packet), HIBYTE(max_packet), 0x00U
#elif BA2_HYPERRAM_BUFFERS
#define GS_USB_CFG_DESC_SIZE    48U
#define GS_USB_RECORDS_DESC(max_packet) , \
  0x09U, USB_DESC_TYPE_INTERFACE, 0x01U, 0x00U, \
  0x01U, 0xFFU, 0x00U, 0x00U, 0x00U, \
  0x07U, USB_DESC_TYPE_ENDPOINT, GS_USB_RECORDS_EP, 0x02U, \
  LOBYTE(max_packet), HIBYTE(max_packet), 0x00U
#else
#define GS_USB_CFG_DESC_SIZE    32U
#define GS_USB_RECORDS_DESC(max_packet)
#endif

__ALIGN_BEGIN static uint8_t USBD_GS_USB_FSCfgDesc[GS_USB_CFG_DESC_SIZE] __ALIGN_END =
{
  0x09U, USB_DESC_TYPE_CONFIGURATION, GS_USB_CFG_DESC_SIZE, 0x00U,
  GS_USB_INTERFACES, 0x01U, 0x00U, 0x80U, GS_USB_MAX_POWER,

  0x09U, USB_DESC_TYPE_INTERFACE, 0x00U, 0x00U,
  0x02U, 0xFFU, 0x00U, 0x00U, 0x00U,

  0x07U, USB_DESC_TYPE_ENDPOINT, GS_USB_OUT_EP, 0x02U,
  LOBYTE(GS_USB_FS_MAX_PACKET_SIZE), HIBYTE(GS_USB_FS_MAX_PACKET_SIZE), 0x00U,

  0x07U, USB_DESC_TYPE_ENDPOINT, GS_USB_IN_EP, 0x02U,
  LOBYTE(GS_USB_FS_MAX_PACKET_SIZE), HIBYTE(GS_USB_FS_MAX_PACKET_SIZE), 0x00U
  GS_USB_RECORDS_DESC(GS_USB_FS_MAX_PACKET_SIZE)
};

__ALIGN_BEGIN static uint8_t USBD_GS_USB_HSCfgDesc[GS_USB_CFG_DESC_SIZE] __ALIGN_END =
{
  0x09U, USB_DESC_TYPE_CONFIGURATION, GS_USB_CFG_DESC_SIZE, 0x00U,
  GS_USB_INTERFACES, 0x01U, 0x00U, 0x80U, GS_USB_MAX_POWER,

  0x09U, USB_DESC_TYPE_INTERFACE, 0x00U, 0x00U,
  0x02U, 0xFFU, 0x00U, 0x00U, 0x00U,

  0x07U, USB_DESC_TYPE_ENDPOINT, GS_USB_OUT_EP, 0x02U,
  LOBYTE(GS_USB_HS_MAX_PACKET_SIZE), HIBYTE(GS_USB_HS_MAX_PACKET_SIZE), 0x00U,

  0x07U, USB_DESC_TYPE_ENDPOINT, GS_USB_IN_EP, 0x02U,
  LOBYTE(GS_USB_HS_MAX_PACKET_SIZE), HIBYTE(GS_USB_HS_MAX_PACKET_SIZE), 0x00U
  GS_USB_RECORDS_DESC(GS_USB_HS_MAX_PACKET_SIZE)
};

__ALIGN_BEGIN static uint8_t USBD_GS_USB_DeviceQualifierDesc[USB_LEN_DEV_QUALIFIER_DESC] __ALIGN_END =
{
  USB_LEN_DEV_QUALIFIER_DESC, USB_DESC_TYPE_DEVICE_QUALIFIER,
  0x01U, 0x02U, 0x00U, 0x00U, 0x00U,
  USB_MAX_EP0_SIZE, 0x01U, 0x00U
};

static uint16_t USBD_GS_USB_MaxPacket(const USBD_HandleTypeDef *pdev)
{
  return (pdev->dev_speed == USBD_SPEED_HIGH) ?
         GS_USB_HS_MAX_PACKET_SIZE : GS_USB_FS_MAX_PACKET_SIZE;
}

static uint8_t USBD_GS_USB_Init(USBD_HandleTypeDef *pdev, uint8_t cfgidx)
{
  uint16_t max_packet = USBD_GS_USB_MaxPacket(pdev);

  UNUSED(cfgidx);
  (void)USBD_memset(&gs_handle, 0, sizeof(gs_handle));
  GS_USB_Stats_Init();

  pdev->pClassDataCmsit[pdev->classId] = &gs_handle;
  pdev->pClassData = &gs_handle;

  (void)USBD_LL_OpenEP(pdev, GS_USB_IN_EP, USBD_EP_TYPE_BULK, max_packet);
  pdev->ep_in[GS_USB_IN_EP & 0x0FU].is_used = 1U;
  pdev->ep_in[GS_USB_IN_EP & 0x0FU].maxpacket = max_packet;

  (void)USBD_LL_OpenEP(pdev, GS_USB_OUT_EP, USBD_EP_TYPE_BULK, max_packet);
  pdev->ep_out[GS_USB_OUT_EP & 0x0FU].is_used = 1U;
  pdev->ep_out[GS_USB_OUT_EP & 0x0FU].maxpacket = max_packet;
  (void)USBD_LL_PrepareReceive(pdev, GS_USB_OUT_EP,
                               gs_rx_buffer, sizeof(gs_rx_buffer));
#if BA2_HYPERRAM_BUFFERS
  (void)USBD_LL_OpenEP(pdev, GS_USB_RECORDS_EP, USBD_EP_TYPE_BULK, max_packet);
  pdev->ep_in[GS_USB_RECORDS_EP & 0x0FU].is_used = 1U;
  pdev->ep_in[GS_USB_RECORDS_EP & 0x0FU].maxpacket = max_packet;
#endif
#if BA2_CAN_PLAYBACK
  (void)USBD_LL_OpenEP(pdev, GS_USB_PLAY_EP, USBD_EP_TYPE_BULK, max_packet);
  pdev->ep_out[GS_USB_PLAY_EP & 0x0FU].is_used = 1U;
  pdev->ep_out[GS_USB_PLAY_EP & 0x0FU].maxpacket = max_packet;
  (void)USBD_LL_PrepareReceive(pdev, GS_USB_PLAY_EP,
                               play_buffer, sizeof(play_buffer));
#endif
  return (uint8_t)USBD_OK;
}

static uint8_t USBD_GS_USB_DeInit(USBD_HandleTypeDef *pdev, uint8_t cfgidx)
{
  UNUSED(cfgidx);
  GS_USB_App_RequestStopAll();

  (void)USBD_LL_CloseEP(pdev, GS_USB_IN_EP);
  pdev->ep_in[GS_USB_IN_EP & 0x0FU].is_used = 0U;
  (void)USBD_LL_CloseEP(pdev, GS_USB_OUT_EP);
  pdev->ep_out[GS_USB_OUT_EP & 0x0FU].is_used = 0U;
#if BA2_HYPERRAM_BUFFERS
  CAN_Buffers_CancelRead();
  (void)USBD_LL_CloseEP(pdev, GS_USB_RECORDS_EP);
  pdev->ep_in[GS_USB_RECORDS_EP & 0x0FU].is_used = 0U;
#endif
#if BA2_CAN_PLAYBACK
  CAN_Play_UsbClosed();
  (void)USBD_LL_CloseEP(pdev, GS_USB_PLAY_EP);
  pdev->ep_out[GS_USB_PLAY_EP & 0x0FU].is_used = 0U;
#endif

  (void)USBD_memset(&gs_handle, 0, sizeof(gs_handle));
  pdev->pClassDataCmsit[pdev->classId] = NULL;
  pdev->pClassData = NULL;
  return (uint8_t)USBD_OK;
}

static uint8_t GS_USB_SendDeviceConfig(USBD_HandleTypeDef *pdev,
                                       uint16_t requested)
{
  GS_USB_DeviceConfig config =
      {{0U, 0U, 0U}, (uint8_t)(GS_USB_App_ChannelCount() - 1U), 2U, 2U};
  uint16_t length = (requested < sizeof(config)) ? requested : sizeof(config);

  (void)memcpy(gs_ctrl_buffer, &config, sizeof(config));
  return (uint8_t)USBD_CtlSendData(pdev, gs_ctrl_buffer, length);
}

static uint8_t GS_USB_SendBitTimingConst(USBD_HandleTypeDef *pdev,
                                         uint16_t requested)
{
  GS_USB_BitTimingConst constants =
  {
    GS_USB_FEATURES,
    CAN_Sniffer_GetKernelClockHz(),
    1U, 256U,
    1U, 128U,
    128U,
    1U, 512U, 1U
  };
  uint16_t length = (requested < sizeof(constants)) ? requested : sizeof(constants);

  (void)memcpy(gs_ctrl_buffer, &constants, sizeof(constants));
  return (uint8_t)USBD_CtlSendData(pdev, gs_ctrl_buffer, length);
}

static uint8_t GS_USB_SendBitTimingConstExtended(USBD_HandleTypeDef *pdev,
                                                 uint16_t requested)
{
  GS_USB_BitTimingConstExtended constants =
  {
    GS_USB_FEATURES,
    CAN_Sniffer_GetKernelClockHz(),
    1U, 256U,
    1U, 128U,
    128U,
    1U, 512U, 1U,
    1U, 32U,
    1U, 16U,
    16U,
    1U, 32U, 1U
  };
  uint16_t length = (requested < sizeof(constants)) ? requested : sizeof(constants);

  (void)memcpy(gs_ctrl_buffer, &constants, sizeof(constants));
  return (uint8_t)USBD_CtlSendData(pdev, gs_ctrl_buffer, length);
}

#if BA2_HYPERRAM_BUFFERS
static uint8_t GS_USB_Ba2Setup(USBD_HandleTypeDef *pdev,
                               USBD_SetupReqTypedef *req)
{
  bool in = (req->bmRequest & GS_USB_DIR_IN) != 0U;

  /* A new request ends one the PC has given up. */
  CAN_Buffers_CancelRead();
  if (gs_handle.records_busy != 0U)
  {
    (void)USBD_LL_CloseEP(pdev, GS_USB_RECORDS_EP);
    (void)USBD_LL_FlushEP(pdev, GS_USB_RECORDS_EP);
    (void)USBD_LL_OpenEP(pdev, GS_USB_RECORDS_EP, USBD_EP_TYPE_BULK,
                         USBD_GS_USB_MaxPacket(pdev));
    gs_handle.records_busy = 0U;
  }

  if (in && (req->bRequest == GS_USB_BA2_STATUS))
  {
    CAN_BuffersStatus status;

    CAN_Buffers_GetStatus(&status);
    (void)memcpy(gs_ctrl_buffer, &status, sizeof(status));
    return (uint8_t)USBD_CtlSendData(
        pdev, gs_ctrl_buffer,
        (req->wLength < sizeof(status)) ? req->wLength : sizeof(status));
  }
  if (!in && (req->bRequest == GS_USB_BA2_READ) && (req->wLength == 0U) &&
      CAN_Buffers_RequestRead(req->wValue | ((uint32_t)req->wIndex << 16)))
  {
    /* The records follow on GS_USB_RECORDS_EP, see USBD_GS_USB_SendRecords().*/
    return (uint8_t)USBD_CtlSendStatus(pdev);
  }
  if (!in && (req->bRequest == GS_USB_BA2_ARM) &&
      (req->wLength == sizeof(CAN_TriggerConfig)))
  {
    gs_handle.pending_request = req->bRequest;
    gs_handle.pending_channel = 0U;
    gs_handle.pending_length = req->wLength;
    gs_handle.pending_valid = 1U;
    return (uint8_t)USBD_CtlPrepareRx(pdev, gs_ctrl_buffer, req->wLength);
  }
  if (!in && (req->bRequest == GS_USB_BA2_FORCE) && (req->wLength == 0U))
  {
    CAN_Buffers_RequestForce();
    return (uint8_t)USBD_CtlSendStatus(pdev);
  }
  if (!in && (req->bRequest == GS_USB_BA2_DISARM) && (req->wLength == 0U))
  {
    CAN_Buffers_RequestDisarm();
    return (uint8_t)USBD_CtlSendStatus(pdev);
  }

  USBD_CtlError(pdev, req);
  return (uint8_t)USBD_FAIL;
}
#endif

/* Returns false when it is another request. */
static bool GS_USB_HealthSetup(USBD_HandleTypeDef *pdev,
                               USBD_SetupReqTypedef *req)
{
  uint32_t length = 0U;

  if ((req->bmRequest & GS_USB_DIR_IN) != 0U)
  {
    switch (req->bRequest)
    {
      case GS_USB_BA2_VERSION:
        Health_GetVersion(&health_answer.version);
        length = sizeof(health_answer.version);
        break;
      case GS_USB_BA2_HEALTH:
        Health_GetStatus(&health_answer.status);
        length = sizeof(health_answer.status);
        break;
      case GS_USB_BA2_ERRORS:
        /* A line that a reset has cut off is left out as an empty one. */
        while ((length < sizeof(health_answer.errors)) &&
               ((req->wValue + (length / sizeof(FaultLog_Entry))) <
                FAULT_LOG_ENTRIES) &&
               ((req->wValue + (length / sizeof(FaultLog_Entry))) <
                FaultLog_Total()))
        {
          FaultLog_Entry *entry =
              &health_answer.errors[length / sizeof(FaultLog_Entry)];

          if (!FaultLog_Get(req->wValue + (length / sizeof(FaultLog_Entry)),
                            entry))
          {
            (void)memset(entry, 0, sizeof(*entry));
          }
          length += sizeof(FaultLog_Entry);
        }
        break;
      default:
        return false;
    }
    (void)USBD_CtlSendData(pdev, (uint8_t *)&health_answer,
                           (req->wLength < length) ? req->wLength : length);
    return true;
  }

  if ((req->bRequest == GS_USB_BA2_RESTART) &&
      (req->wValue == GS_USB_RESTART_KEY) && (req->wLength == 0U))
  {
    /* The answer goes out first. Works while the main loop hangs. */
    (void)USBD_CtlSendStatus(pdev);
    Health_RequestRestart(RESET_COMMAND_USB);
    return true;
  }
  if ((req->bRequest == GS_USB_BA2_TIME) &&
      (req->wLength == sizeof(Clock_Setting)))
  {
    gs_handle.pending_request = req->bRequest;
    gs_handle.pending_channel = 0U;
    gs_handle.pending_length = req->wLength;
    gs_handle.pending_valid = 1U;
    (void)USBD_CtlPrepareRx(pdev, gs_ctrl_buffer, req->wLength);
    return true;
  }
  return false;
}

#if BA2_CAN_PLAYBACK
/* Returns false when it is another request. */
static bool GS_USB_PlaySetup(USBD_HandleTypeDef *pdev,
                             USBD_SetupReqTypedef *req)
{
  bool in = (req->bmRequest & GS_USB_DIR_IN) != 0U;

  if (in && (req->bRequest == GS_USB_BA2_PLAY_STATUS))
  {
    CAN_Play_GetStatus(&play_status);
    (void)USBD_CtlSendData(
        pdev, (uint8_t *)&play_status,
        (req->wLength < sizeof(play_status)) ? req->wLength
                                             : sizeof(play_status));
    return true;
  }
  if (!in && (req->bRequest == GS_USB_BA2_PLAY_START) &&
      (req->wLength == 0U) && CAN_Play_Start(req->wValue))
  {
    (void)USBD_CtlSendStatus(pdev);
    return true;
  }
  if (!in && (req->bRequest == GS_USB_BA2_PLAY_STOP) && (req->wLength == 0U))
  {
    CAN_Play_Stop();
    (void)USBD_CtlSendStatus(pdev);
    return true;
  }
  if (!in && (req->bRequest == GS_USB_BA2_PLAY_PREPARE) &&
      (req->wLength == sizeof(CAN_PlayConfig)))
  {
    gs_handle.pending_request = req->bRequest;
    gs_handle.pending_channel = 0U;
    gs_handle.pending_length = req->wLength;
    gs_handle.pending_valid = 1U;
    (void)USBD_CtlPrepareRx(pdev, gs_ctrl_buffer, req->wLength);
    return true;
  }
  if ((req->bRequest >= GS_USB_BA2_PLAY_STATUS) &&
      (req->bRequest <= GS_USB_BA2_PLAY_STOP))
  {
    USBD_CtlError(pdev, req);
    return true;
  }
  return false;
}
#endif

static uint8_t USBD_GS_USB_Setup(USBD_HandleTypeDef *pdev,
                                 USBD_SetupReqTypedef *req)
{
  /* Static: EP0 data is sent from the FIFO interrupt after this returns. */
  static uint8_t alternate_setting = 0U;
  static uint16_t status = 0U;
  uint8_t channel_valid =
      (req->wValue < GS_USB_App_ChannelCount()) ? 1U : 0U;

  if ((req->bmRequest & USB_REQ_TYPE_MASK) == USB_REQ_TYPE_VENDOR)
  {
    /* Windows, while it looks for a driver. */
    if ((req->bmRequest ==
         (GS_USB_DIR_IN | USB_REQ_TYPE_VENDOR | USB_REQ_RECIPIENT_DEVICE)) &&
        (req->bRequest == GS_WINUSB_REQUEST) &&
        (req->wIndex == GS_WINUSB_DESCRIPTOR_INDEX))
    {
      uint16_t length;
      const uint8_t *set = GS_WinUsb_DescriptorSet(GS_USB_INTERFACES, &length);

      return (uint8_t)USBD_CtlSendData(
          pdev, (uint8_t *)set, (req->wLength < length) ? req->wLength : length);
    }
    if (((req->bmRequest & USB_REQ_RECIPIENT_MASK) ==
         USB_REQ_RECIPIENT_DEVICE) && GS_USB_HealthSetup(pdev, req))
    {
      return (uint8_t)USBD_OK;
    }
#if BA2_CAN_PLAYBACK
    if (((req->bmRequest & USB_REQ_RECIPIENT_MASK) ==
         USB_REQ_RECIPIENT_DEVICE) && GS_USB_PlaySetup(pdev, req))
    {
      return (uint8_t)USBD_OK;
    }
#endif
#if BA2_HYPERRAM_BUFFERS
    if ((req->bmRequest & USB_REQ_RECIPIENT_MASK) == USB_REQ_RECIPIENT_DEVICE)
    {
      return GS_USB_Ba2Setup(pdev, req);
    }
#endif
    if (((req->bmRequest & USB_REQ_RECIPIENT_MASK) != USB_REQ_RECIPIENT_INTERFACE) ||
        (req->wIndex != 0U))
    {
      USBD_CtlError(pdev, req);
      return (uint8_t)USBD_FAIL;
    }

    if ((req->bmRequest & GS_USB_DIR_IN) != 0U)
    {
      if ((req->bRequest == GS_USB_BREQ_DEVICE_CONFIG) && (req->wValue == 1U))
      {
        return GS_USB_SendDeviceConfig(pdev, req->wLength);
      }
#if GS_USB_FRAME_TIMES
      if (req->bRequest == GS_USB_BREQ_TIMESTAMP)
      {
        uint32_t now = (uint32_t)CAN_Sniffer_GetTimeUs();

        (void)memcpy(gs_ctrl_buffer, &now, sizeof(now));
        return (uint8_t)USBD_CtlSendData(
            pdev, gs_ctrl_buffer,
            (req->wLength < sizeof(now)) ? req->wLength : sizeof(now));
      }
#endif
      if ((req->bRequest == GS_USB_BREQ_GET_STATE) && (channel_valid != 0U))
      {
        GS_USB_DeviceState state;

        GS_USB_App_GetState((uint8_t)req->wValue, &state);
        (void)memcpy(gs_ctrl_buffer, &state, sizeof(state));
        return (uint8_t)USBD_CtlSendData(
            pdev, gs_ctrl_buffer,
            (req->wLength < sizeof(state)) ? req->wLength : sizeof(state));
      }
      if ((req->bRequest == GS_USB_BREQ_BT_CONST) && (channel_valid != 0U))
      {
        return GS_USB_SendBitTimingConst(pdev, req->wLength);
      }
      if ((req->bRequest == GS_USB_BREQ_BT_CONST_EXT) && (channel_valid != 0U))
      {
        return GS_USB_SendBitTimingConstExtended(pdev, req->wLength);
      }
    }
    else if (((req->bRequest == GS_USB_BREQ_HOST_FORMAT) &&
              (req->wValue == 1U) &&
              (req->wLength == sizeof(GS_USB_HostConfig))) ||
             ((req->bRequest == GS_USB_BREQ_BITTIMING) &&
              (channel_valid != 0U) &&
              (req->wLength == sizeof(GS_USB_BitTiming))) ||
             ((req->bRequest == GS_USB_BREQ_DATA_BITTIMING) &&
              (channel_valid != 0U) &&
              (req->wLength == sizeof(GS_USB_BitTiming))) ||
             ((req->bRequest == GS_USB_BREQ_MODE) &&
              (channel_valid != 0U) &&
              (req->wLength == sizeof(GS_USB_Mode))))
    {
      gs_handle.pending_request = req->bRequest;
      gs_handle.pending_channel =
          (req->bRequest == GS_USB_BREQ_HOST_FORMAT) ? 0U : (uint8_t)req->wValue;
      gs_handle.pending_length = req->wLength;
      gs_handle.pending_valid = 1U;
      return (uint8_t)USBD_CtlPrepareRx(pdev, gs_ctrl_buffer, req->wLength);
    }

    USBD_CtlError(pdev, req);
    return (uint8_t)USBD_FAIL;
  }

  if ((req->bmRequest & USB_REQ_TYPE_MASK) == USB_REQ_TYPE_STANDARD)
  {
    switch (req->bRequest)
    {
      case USB_REQ_GET_STATUS:
        return (uint8_t)USBD_CtlSendData(pdev, (uint8_t *)&status, 2U);
      case USB_REQ_GET_INTERFACE:
        return (uint8_t)USBD_CtlSendData(pdev, &alternate_setting, 1U);
      case USB_REQ_SET_INTERFACE:
        if (req->wValue == 0U)
        {
          return (uint8_t)USBD_OK;
        }
        break;
      case USB_REQ_CLEAR_FEATURE:
        return (uint8_t)USBD_OK;
      default:
        break;
    }
  }

  USBD_CtlError(pdev, req);
  return (uint8_t)USBD_FAIL;
}

static uint8_t USBD_GS_USB_EP0_RxReady(USBD_HandleTypeDef *pdev)
{
  uint8_t request;
  uint8_t channel;

  UNUSED(pdev);
  if (gs_handle.pending_valid == 0U)
  {
    return (uint8_t)USBD_FAIL;
  }

  request = gs_handle.pending_request;
  channel = gs_handle.pending_channel;
  gs_handle.pending_valid = 0U;

  if (request == GS_USB_BA2_TIME)
  {
    Clock_Setting setting;

    (void)memcpy(&setting, gs_ctrl_buffer, sizeof(setting));
    Clock_Set(&setting);
    return (uint8_t)USBD_OK;
  }
#if BA2_CAN_PLAYBACK
  if (request == GS_USB_BA2_PLAY_PREPARE)
  {
    CAN_PlayConfig config;
    (void)memcpy(&config, gs_ctrl_buffer, sizeof(config));
    return CAN_Play_Prepare(&config) ? (uint8_t)USBD_OK : (uint8_t)USBD_FAIL;
  }
#endif
#if BA2_HYPERRAM_BUFFERS
  if (request == GS_USB_BA2_ARM)
  {
    CAN_TriggerConfig trigger;
    (void)memcpy(&trigger, gs_ctrl_buffer, sizeof(trigger));
    CAN_Buffers_RequestArm(&trigger);
    return (uint8_t)USBD_OK;
  }
#endif

  if (request == GS_USB_BREQ_HOST_FORMAT)
  {
    GS_USB_HostConfig config;
    (void)memcpy(&config, gs_ctrl_buffer, sizeof(config));
    return (config.byte_order == 0x0000BEEFUL) ?
           (uint8_t)USBD_OK : (uint8_t)USBD_FAIL;
  }

  /* Bit timing and mode: applied by GS_USB_App_Task() in the main loop. */
  if (!GS_USB_App_QueueControl(request, channel, gs_ctrl_buffer,
                               gs_handle.pending_length))
  {
    return (uint8_t)USBD_FAIL;
  }
#if BA2_CAN_TX
  /* A frame that still waits was meant for the channel as it was before. */
  if ((request == GS_USB_BREQ_MODE) && (gs_handle.held_length != 0U) &&
      (gs_rx_buffer[offsetof(GS_USB_HostFrame, channel)] == channel))
  {
    gs_handle.held_length = 0U;
    (void)USBD_LL_PrepareReceive(pdev, GS_USB_OUT_EP,
                                 gs_rx_buffer, sizeof(gs_rx_buffer));
  }
#endif
  return (uint8_t)USBD_OK;
}

static uint8_t USBD_GS_USB_DataIn(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
  uint8_t *next_buffer;
  uint32_t next_length;

  if ((epnum & 0x0FU) == (GS_USB_RECORDS_EP & 0x0FU))
  {
    gs_handle.records_busy = 0U;
    return (uint8_t)USBD_OK;
  }
  if ((epnum & 0x0FU) != (GS_USB_IN_EP & 0x0FU))
  {
    return (uint8_t)USBD_FAIL;
  }

  completed++;
  GS_USB_Stats_RecordTransferCompleted(gs_handle.tx_length);

  if (gs_handle.tx_pending != 0U)
  {
    next_buffer = gs_handle.tx_pending_buffer;
    next_length = gs_handle.tx_pending_length;
    gs_handle.tx_buffer = next_buffer;
    gs_handle.tx_length = next_length;
    gs_handle.tx_pending = 0U;

    /* Keep the endpoint busy and launch the queued frame from the completion
     * callback. This removes one main-loop round trip between USB transfers. */
    if (USBD_LL_Transmit(pdev, GS_USB_IN_EP,
                         next_buffer, next_length) != USBD_OK)
    {
      gs_handle.tx_busy = 0U;
      GS_USB_Stats_RecordEndpointIdle();
      return (uint8_t)USBD_FAIL;
    }
    GS_USB_Stats_RecordTransferStarted();
  }
  else
  {
    gs_handle.tx_busy = 0U;
    GS_USB_Stats_RecordEndpointIdle();
  }
  return (uint8_t)USBD_OK;
}

static uint8_t USBD_GS_USB_DataOut(USBD_HandleTypeDef *pdev, uint8_t epnum)
{
#if BA2_CAN_PLAYBACK
  if ((epnum & 0x0FU) == (GS_USB_PLAY_EP & 0x0FU))
  {
    if (CAN_Play_PacketReceived(play_buffer, USBD_LL_GetRxDataSize(pdev, epnum)))
    {
      (void)USBD_LL_PrepareReceive(pdev, GS_USB_PLAY_EP,
                                   play_buffer, sizeof(play_buffer));
    }
    return (uint8_t)USBD_OK;
  }
#endif
  if ((epnum & 0x0FU) != (GS_USB_OUT_EP & 0x0FU))
  {
    return (uint8_t)USBD_FAIL;
  }

#if BA2_CAN_TX
  {
    uint32_t length = USBD_LL_GetRxDataSize(pdev, epnum);

    if (!GS_USB_App_FrameReceived(gs_rx_buffer, length))
    {
      gs_handle.held_length = length;
      return (uint8_t)USBD_OK;
    }
  }
#endif
  /* Without BA2_ENABLE_CAN_TX a frame from the PC is ignored. */
  (void)USBD_LL_PrepareReceive(pdev, GS_USB_OUT_EP,
                               gs_rx_buffer, sizeof(gs_rx_buffer));
  return (uint8_t)USBD_OK;
}

static uint8_t *USBD_GS_USB_GetHSCfgDesc(uint16_t *length)
{
  *length = sizeof(USBD_GS_USB_HSCfgDesc);
  return USBD_GS_USB_HSCfgDesc;
}

static uint8_t *USBD_GS_USB_GetFSCfgDesc(uint16_t *length)
{
  *length = sizeof(USBD_GS_USB_FSCfgDesc);
  return USBD_GS_USB_FSCfgDesc;
}

static uint8_t *USBD_GS_USB_GetOtherSpeedCfgDesc(uint16_t *length)
{
  *length = sizeof(USBD_GS_USB_FSCfgDesc);
  return USBD_GS_USB_FSCfgDesc;
}

static uint8_t *USBD_GS_USB_GetDeviceQualifierDesc(uint16_t *length)
{
  *length = sizeof(USBD_GS_USB_DeviceQualifierDesc);
  return USBD_GS_USB_DeviceQualifierDesc;
}

uint8_t USBD_GS_USB_Transmit(USBD_HandleTypeDef *pdev,
                             uint8_t *buffer,
                             uint32_t length)
{
  USBD_StatusTypeDef status;
  uint32_t primask;
  uint8_t start_now = 0U;

  if ((pdev == NULL) || (buffer == NULL) ||
      (length < GS_USB_CLASSIC_HOST_FRAME_SIZE) ||
      (length > sizeof(GS_USB_TimedHostFrame)) ||
      (pdev->dev_state != USBD_STATE_CONFIGURED) ||
      (pdev->pClassData != &gs_handle))
  {
    return (uint8_t)USBD_FAIL;
  }
  primask = __get_PRIMASK();
  __disable_irq();

  if (gs_handle.tx_busy == 0U)
  {
    gs_handle.tx_buffer = buffer;
    gs_handle.tx_length = length;
    gs_handle.tx_busy = 1U;
    start_now = 1U;
  }
  else if (gs_handle.tx_pending == 0U)
  {
    gs_handle.tx_pending_buffer = buffer;
    gs_handle.tx_pending_length = length;
    gs_handle.tx_pending = 1U;
  }
  else
  {
    if (primask == 0U)
    {
      __enable_irq();
    }
    return (uint8_t)USBD_BUSY;
  }

  if (primask == 0U)
  {
    __enable_irq();
  }

  if (start_now == 0U)
  {
    return (uint8_t)USBD_OK;
  }

  status = USBD_LL_Transmit(pdev, GS_USB_IN_EP, buffer, length);
  if (status != USBD_OK)
  {
    primask = __get_PRIMASK();
    __disable_irq();
    gs_handle.tx_busy = 0U;
    if (primask == 0U)
    {
      __enable_irq();
    }
  }
  else
  {
    GS_USB_Stats_RecordTransferStarted();
  }
  return (uint8_t)status;
}

uint8_t USBD_GS_USB_SendRecords(USBD_HandleTypeDef *pdev,
                                uint8_t *buffer,
                                uint32_t length)
{
  if ((pdev->dev_state != USBD_STATE_CONFIGURED) ||
      (pdev->pClassData != &gs_handle) || (gs_handle.records_busy != 0U))
  {
    return (uint8_t)USBD_FAIL;
  }
  gs_handle.records_busy = 1U;
  return (uint8_t)USBD_LL_Transmit(pdev, GS_USB_RECORDS_EP, buffer, length);
}

#if BA2_CAN_TX
void USBD_GS_USB_RetryOut(USBD_HandleTypeDef *pdev)
{
  uint32_t primask;

  if (gs_handle.held_length == 0U)
  {
    return;
  }
  primask = __get_PRIMASK();
  __disable_irq();
  if ((gs_handle.held_length != 0U) &&
      GS_USB_App_FrameReceived(gs_rx_buffer, gs_handle.held_length))
  {
    gs_handle.held_length = 0U;
    (void)USBD_LL_PrepareReceive(pdev, GS_USB_OUT_EP,
                                 gs_rx_buffer, sizeof(gs_rx_buffer));
  }
  if (primask == 0U)
  {
    __enable_irq();
  }
}
#endif

#if BA2_CAN_PLAYBACK
void USBD_GS_USB_PlayRoom(USBD_HandleTypeDef *pdev)
{
  uint32_t primask = __get_PRIMASK();

  __disable_irq();
  if ((pdev->dev_state == USBD_STATE_CONFIGURED) &&
      (pdev->pClassData == &gs_handle) && CAN_Play_TakeHeld())
  {
    (void)USBD_LL_PrepareReceive(pdev, GS_USB_PLAY_EP,
                                 play_buffer, sizeof(play_buffer));
  }
  if (primask == 0U)
  {
    __enable_irq();
  }
}
#endif

uint8_t USBD_GS_USB_TxSlotsAvailable(USBD_HandleTypeDef *pdev)
{
  uint8_t used;

  if ((pdev == NULL) || (pdev->dev_state != USBD_STATE_CONFIGURED) ||
      (pdev->pClassData != &gs_handle))
  {
    return 0U;
  }

  used = (gs_handle.tx_busy != 0U) ? 1U : 0U;
  used += (gs_handle.tx_pending != 0U) ? 1U : 0U;
  return (uint8_t)(2U - used);
}

uint32_t USBD_GS_USB_Completed(void)
{
  return completed;
}
