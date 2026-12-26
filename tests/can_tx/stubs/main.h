/* Just enough of main.h, the HAL and the USB device library to build the CAN
 * and gs_usb sources on a PC. Registers are C++ objects, so that reading one
 * lets the simulated time and interrupts run (test_can_tx.cpp). */
#ifndef MAIN_H
#define MAIN_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* usbd_gs_usb.h includes this inside extern "C". */
extern "C++" {

#define UNUSED(x) ((void)(x))

/* ---- switches ---- */
#define BA2_ENABLE_CAN 1
#define BA2_ENABLE_CAN_ISO 1
#define BA2_ENABLE_USB 1
#define BA2_CAN_HOST_CONTROLLED 1
#define BA2_CAN_TX TEST_CAN_TX
#define BA2_HYPERRAM_BUFFERS TEST_HYPERRAM
#define BA2_CAN_PLAYBACK (TEST_CAN_TX && TEST_HYPERRAM)
#define BA2_ENABLE_SD 0
#define BA2_HYPERRAM_SIZE_BYTES (16U * 1024U * 1024U)
#define BA2_TRIGGER_AT_BOOT 1
#define BA2_TEST_USB_STALL_MS 0
#define BA2_PRODUCTION 0
#define BA2_CAN_NOMINAL_BITRATE 1000000U
#define BA2_CAN_DATA_BITRATE 5000000U
#define BA2_CAN_DATA_5M_SEG1 12U

/* ---- core ---- */
void Sim_Tick(void);
extern uint32_t sim_primask;
#define __DMB() ((void)0)
#define __DSB() ((void)0)
#define __ISB() ((void)0)
#define __NVIC_PRIO_BITS 4U
static inline uint32_t __get_BASEPRI(void) { return 0U; }
static inline void __set_BASEPRI(uint32_t priority) { (void)priority; }
static inline void __set_BASEPRI_MAX(uint32_t priority) { (void)priority; }
static inline uint32_t __get_PRIMASK(void) { return sim_primask; }
static inline void __disable_irq(void) { sim_primask = 1U; }
static inline void __enable_irq(void) { sim_primask = 0U; }
uint32_t HAL_GetTick(void);
typedef enum { HAL_OK = 0, HAL_ERROR } HAL_StatusTypeDef;
#define DISABLE 0
#define ENABLE 1
#define RCC_PERIPHCLK_FDCAN 0
static inline uint32_t HAL_RCCEx_GetPeriphCLKFreq(uint32_t) { return 80000000U; }
static inline uint32_t HAL_RCC_GetPCLK1Freq(void) { return 132000000U; }
#define __HAL_RCC_TIM3_CLK_ENABLE() ((void)0)
void Error_Handler(void);

struct Plain { uint32_t DEMCR, CTRL, CYCCNT; };
extern Plain sim_core;
#define CoreDebug (&sim_core)
#define DWT (&sim_core)
#define CoreDebug_DEMCR_TRCENA_Msk 1U
#define DWT_CTRL_CYCCNTENA_Msk 1U
struct TimerCount { operator uint32_t() const; };
struct TimerStatus { uint32_t v; void operator=(uint32_t w) { v &= w; } };
struct Timer { uint32_t CR1, PSC, ARR, EGR, DIER, CCR1; TimerStatus SR; TimerCount CNT; };
extern Timer sim_tim3;
#define TIM3 (&sim_tim3)
#define TIM_EGR_UG 1U
#define TIM_CR1_CEN 1U
#define TIM_SR_CC1IF 2U
#define TIM_DIER_CC1IE 2U
enum IRQn_Type { TIM3_IRQn, OTG_HS_IRQn, DMA1_Stream0_IRQn, PVD_AVD_IRQn, SIM_IRQS };
extern uint32_t sim_priority[SIM_IRQS];
extern bool sim_tim3_on, sim_tim3_pending;
static inline void HAL_NVIC_SetPriority(IRQn_Type i, uint32_t p, uint32_t) { sim_priority[i] = p; }
static inline void NVIC_DisableIRQ(IRQn_Type) { sim_tim3_on = false; }
static inline void NVIC_EnableIRQ(IRQn_Type) { sim_tim3_on = true; }
static inline void NVIC_SetPendingIRQ(IRQn_Type) { sim_tim3_pending = true; }
void TIM3_IRQHandler(void);

void SimFdcanReset(void);
#define __HAL_RCC_FDCAN_FORCE_RESET() SimFdcanReset()
#define __HAL_RCC_FDCAN_RELEASE_RESET() ((void)0)
struct GPIO_TypeDef { uint32_t IDR; };
extern GPIO_TypeDef sim_gpio;        /* receive lines of both channels */
#define GPIOF (&sim_gpio)
#define GPIOD (&sim_gpio)
#define GPIO_PIN_0 1U
#define GPIO_PIN_6 64U

/* ---- FDCAN ---- */
struct SimCan;
struct Reg
{
  SimCan *can; int kind;
  operator uint32_t() const;
  void operator=(uint32_t v);
};
struct FDCAN_GlobalTypeDef { Reg RXF0S, RXF0A, TXEFS, TXBCR, TXBRP, CCCR, IR, PSR, ECR, TXEFA, TXFQS, TXBAR; };
#define FDCAN_RXF0S_F0FL 0x7FU
#define FDCAN_RXF0S_F0GI 0x3F00U
#define FDCAN_RXF0S_F0GI_Pos 8U
#define FDCAN_RXF0S_RF0L (1U << 25)
#define FDCAN_TXEFS_EFFL 0x3FU
#define FDCAN_TXEFS_EFFL_Pos 0U
#define FDCAN_TXEFS_EFGI 0x1F00U
#define FDCAN_TXEFS_EFGI_Pos 8U
#define FDCAN_TXFQS_TFQPI 0x1F0000U
#define FDCAN_TXFQS_TFQPI_Pos 16U
#define FDCAN_CCCR_INIT 1U
#define FDCAN_IR_RF0L (1U << 3)
#define FDCAN_IR_EP (1U << 23)
#define FDCAN_IR_EW (1U << 24)
#define FDCAN_IR_BO (1U << 25)
#define FDCAN_IR_PEA (1U << 27)
#define FDCAN_IR_PED (1U << 28)
#define FDCAN_PSR_LEC 7U
#define FDCAN_PSR_LEC_Pos 0U
#define FDCAN_PSR_EP (1U << 5)
#define FDCAN_PSR_EW (1U << 6)
#define FDCAN_PSR_BO (1U << 7)
#define FDCAN_PSR_DLEC 0x700U
#define FDCAN_PSR_DLEC_Pos 8U
#define FDCAN_ECR_TEC 0xFFU
#define FDCAN_ECR_TEC_Pos 0U
#define FDCAN_ECR_REC 0x7F00U
#define FDCAN_ECR_REC_Pos 8U
#define FDCAN_ECR_RP 0x8000U
#define FDCAN_ECR_CEL 0xFF0000U
#define FDCAN_ECR_CEL_Pos 16U
enum { FDCAN_FRAME_CLASSIC = 0, FDCAN_FRAME_FD_BRS = 0x300 };
enum { FDCAN_MODE_NORMAL = 0, FDCAN_MODE_BUS_MONITORING = 2 };
enum { FDCAN_DATA_BYTES_8 = 4, FDCAN_DATA_BYTES_64 = 18, FDCAN_TX_FIFO_OPERATION = 0 };
enum { FDCAN_ACCEPT_IN_RX_FIFO0, FDCAN_FILTER_REMOTE, FDCAN_TIMESTAMP_PRESC_1,
       FDCAN_TIMESTAMP_EXTERNAL };
#define FDCAN_STANDARD_ID 0U
#define FDCAN_EXTENDED_ID 0x40000000U
#define FDCAN_DATA_FRAME 0U
#define FDCAN_REMOTE_FRAME 0x20000000U
#define FDCAN_ESI_ACTIVE 0U
#define FDCAN_ESI_PASSIVE 0x80000000U
#define FDCAN_BRS_OFF 0U
#define FDCAN_BRS_ON 0x00100000U
#define FDCAN_CLASSIC_CAN 0U
#define FDCAN_FD_CAN 0x00200000U
#define FDCAN_STORE_TX_EVENTS 0x00800000U
struct FDCAN_InitTypeDef
{
  uint32_t FrameFormat, Mode, AutoRetransmission, TransmitPause, ProtocolException,
      NominalPrescaler, NominalSyncJumpWidth, NominalTimeSeg1, NominalTimeSeg2,
      DataPrescaler, DataSyncJumpWidth, DataTimeSeg1, DataTimeSeg2, MessageRAMOffset,
      StdFiltersNbr, ExtFiltersNbr, RxFifo0ElmtsNbr, RxFifo0ElmtSize, RxFifo1ElmtsNbr,
      RxFifo1ElmtSize, RxBuffersNbr, RxBufferSize, TxEventsNbr, TxBuffersNbr,
      TxFifoQueueElmtsNbr, TxFifoQueueMode, TxElmtSize;
};
struct FDCAN_HandleTypeDef
{
  FDCAN_GlobalTypeDef *Instance;
  FDCAN_InitTypeDef Init;
  struct { uint32_t RxFIFO0SA, TxEventFIFOSA, TxFIFOQSA; } msgRam;
};
struct FDCAN_TxHeaderTypeDef
{
  uint32_t Identifier, IdType, TxFrameType, DataLength, ErrorStateIndicator,
      BitRateSwitch, FDFormat, TxEventFifoControl, MessageMarker;
};
HAL_StatusTypeDef HAL_FDCAN_Init(FDCAN_HandleTypeDef *);
HAL_StatusTypeDef HAL_FDCAN_DeInit(FDCAN_HandleTypeDef *);
HAL_StatusTypeDef HAL_FDCAN_Start(FDCAN_HandleTypeDef *);
HAL_StatusTypeDef HAL_FDCAN_Stop(FDCAN_HandleTypeDef *);
HAL_StatusTypeDef HAL_FDCAN_ConfigTxDelayCompensation(FDCAN_HandleTypeDef *, uint32_t, uint32_t);
HAL_StatusTypeDef HAL_FDCAN_EnableTxDelayCompensation(FDCAN_HandleTypeDef *);
HAL_StatusTypeDef HAL_FDCAN_DisableTxDelayCompensation(FDCAN_HandleTypeDef *);
HAL_StatusTypeDef HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef *,
                                                const FDCAN_TxHeaderTypeDef *, const uint8_t *);
static inline HAL_StatusTypeDef HAL_FDCAN_ConfigGlobalFilter(FDCAN_HandleTypeDef *, int, int,
                                                             int, int) { return HAL_OK; }
static inline HAL_StatusTypeDef HAL_FDCAN_ConfigTimestampCounter(FDCAN_HandleTypeDef *, int)
{ return HAL_OK; }
static inline HAL_StatusTypeDef HAL_FDCAN_EnableTimestampCounter(FDCAN_HandleTypeDef *, int)
{ return HAL_OK; }

/* ---- USB device library ---- */
#define __ALIGN_BEGIN
#define __ALIGN_END
#define LOBYTE(x) ((uint8_t)((x) & 0xFFU))
#define HIBYTE(x) ((uint8_t)((x) >> 8))
#define USB_DESC_TYPE_CONFIGURATION 2U
#define USB_DESC_TYPE_INTERFACE 4U
#define USB_DESC_TYPE_ENDPOINT 5U
#define USB_DESC_TYPE_DEVICE_QUALIFIER 6U
#define USB_LEN_DEV_QUALIFIER_DESC 10U
#define USB_MAX_EP0_SIZE 64U
#define USBD_SUPPORT_USER_STRING_DESC 0U
#define USB_REQ_TYPE_MASK 0x60U
#define USB_REQ_TYPE_VENDOR 0x40U
#define USB_REQ_TYPE_STANDARD 0U
#define USB_REQ_RECIPIENT_MASK 3U
#define USB_REQ_RECIPIENT_DEVICE 0U
#define USB_REQ_RECIPIENT_INTERFACE 1U
#define USB_REQ_GET_STATUS 0U
#define USB_REQ_CLEAR_FEATURE 1U
#define USB_REQ_GET_INTERFACE 10U
#define USB_REQ_SET_INTERFACE 11U
#define USBD_memset memset
struct USB_OTG_DeviceTypeDef { uint32_t DSTS; };
struct SimUsb { uint32_t start_of_frame; };
struct PCD_HandleTypeDef { uintptr_t Instance; };
#define USB_OTG_DEVICE_BASE 0U
#define USB_OTG_DSTS_FNSOF 0x3FFF00U
HAL_StatusTypeDef HAL_PCD_DevConnect(PCD_HandleTypeDef *);
HAL_StatusTypeDef HAL_PCD_DevDisconnect(PCD_HandleTypeDef *);
enum { USBD_STATE_DEFAULT = 1, USBD_STATE_CONFIGURED = 3 };
enum { USBD_SPEED_HIGH = 0, USBD_SPEED_FULL = 1, USBD_EP_TYPE_BULK = 2 };
typedef enum { USBD_OK = 0, USBD_BUSY, USBD_FAIL = 3 } USBD_StatusTypeDef;
struct USBD_SetupReqTypedef { uint8_t bmRequest, bRequest; uint16_t wValue, wIndex, wLength; };
struct USBD_HandleTypeDef
{
  uint8_t dev_state, dev_speed; uint32_t classId; void *pClassData; void *pClassDataCmsit[1];
  struct { uint32_t is_used, maxpacket; } ep_in[16], ep_out[16];
};
struct USBD_ClassTypeDef
{
  uint8_t (*Init)(USBD_HandleTypeDef *, uint8_t);
  uint8_t (*DeInit)(USBD_HandleTypeDef *, uint8_t);
  uint8_t (*Setup)(USBD_HandleTypeDef *, USBD_SetupReqTypedef *);
  uint8_t (*EP0_TxSent)(USBD_HandleTypeDef *);
  uint8_t (*EP0_RxReady)(USBD_HandleTypeDef *);
  uint8_t (*DataIn)(USBD_HandleTypeDef *, uint8_t);
  uint8_t (*DataOut)(USBD_HandleTypeDef *, uint8_t);
  uint8_t (*SOF)(USBD_HandleTypeDef *);
  uint8_t (*IsoIn)(USBD_HandleTypeDef *, uint8_t);
  uint8_t (*IsoOut)(USBD_HandleTypeDef *, uint8_t);
  uint8_t *(*GetHS)(uint16_t *), *(*GetFS)(uint16_t *), *(*GetOther)(uint16_t *),
      *(*GetQualifier)(uint16_t *);
};
USBD_StatusTypeDef USBD_LL_Transmit(USBD_HandleTypeDef *, uint8_t, uint8_t *, uint32_t);
USBD_StatusTypeDef USBD_LL_PrepareReceive(USBD_HandleTypeDef *, uint8_t, uint8_t *, uint32_t);
uint32_t USBD_LL_GetRxDataSize(USBD_HandleTypeDef *, uint8_t);
static inline int USBD_LL_OpenEP(USBD_HandleTypeDef *, uint8_t, uint8_t, uint16_t) { return 0; }
static inline int USBD_LL_CloseEP(USBD_HandleTypeDef *, uint8_t) { return 0; }
static inline int USBD_LL_FlushEP(USBD_HandleTypeDef *, uint8_t) { return 0; }
int USBD_CtlSendData(USBD_HandleTypeDef *, uint8_t *, uint32_t);
static inline int USBD_CtlSendStatus(USBD_HandleTypeDef *) { return 0; }
extern bool sim_stalled;
static inline void USBD_CtlError(USBD_HandleTypeDef *, USBD_SetupReqTypedef *) { sim_stalled = true; }
USBD_StatusTypeDef USBD_CtlPrepareRx(USBD_HandleTypeDef *, uint8_t *, uint32_t);
}
#endif
