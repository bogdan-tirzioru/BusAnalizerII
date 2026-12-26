/*
 * PC test of sending: the real can_tx.c, can_sniffer.c, gs_usb_app.c and
 * usbd_gs_usb.c with a simulated CAN bus, FDCAN, USB and Linux gs_usb driver.
 *
 * Time and interrupts also run while the firmware reads a register, so frames
 * arrive and leave between any two steps of the main loop. The PC must get
 * exactly the frames of the bus, in the order of the bus, own ones as echo, and
 * with HyperRAM the exact time at which each one started.
 */
#include "can_buffers.h"
#include "can_play.h"
#include "can_sniffer.h"
#include "can_tx.h"
#include "gs_usb_app.h"
#include "gs_usb_stats.h"
#include "ba2_clock.h"
#include "health.h"
#include "hyperram_dma.h"
#include "sd_logger.h"
#include "usbd_gs_usb.h"
#include "usbd_gs_winusb.h"

#include <deque>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <vector>

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s (t=%llu us)\n", __func__, \
                      __LINE__, #c, (unsigned long long)now_us); exit(1); } } while (0)

/* ---- time, console, unused parts ---- */
/* The 32 bits of the frame time run over after 2 s. */
static uint64_t now_us = 0x100000000ULL - 2000000ULL;
uint32_t sim_primask;
Plain sim_core;
Timer sim_tim3;
void USBD_LL_NoNakInterrupts(USBD_HandleTypeDef *) {}
uint32_t sim_priority[SIM_IRQS] = {15U, 15U, 15U, 15U};
bool sim_stalled, sim_tim3_on, sim_tim3_pending;
FDCAN_HandleTypeDef hfdcan1, hfdcan3;
USBD_HandleTypeDef hUsbDeviceHS;
static bool in_irq, verbose;
static bool in_tim3;
static void Pass(void);              /* 1 us, without interrupts */
/* A register read takes some 50 ns, so the timer interrupt sees time pass. */
TimerCount::operator uint32_t() const
{ if (in_tim3 && rand() % 12 == 0) { Pass(); } return (uint16_t)now_us; }
static void Advance(uint32_t us);
void Sim_Tick(void) { if (!in_irq && (rand() % 4 == 0)) { Advance(1); } }
uint32_t HAL_GetTick(void) { Sim_Tick(); return (uint32_t)(now_us / 1000U); }
void Error_Handler(void) { printf("FAIL Error_Handler\n"); exit(1); }
void Console_Printf(const char *f, ...)
{ if (verbose) { va_list a; va_start(a, f); printf("    "); vprintf(f, a); va_end(a); } }
bool Console_Flush(void) { return true; }

/* Stand-ins for health.c, fault_log.c and ba2_clock.c. */
GPIO_TypeDef sim_gpio = { 0xFFFFFFFFU };
static uint32_t faults[PARTS][FAULTS], restart_reason;
static bool sending_allowed = true;
static Clock_Setting clock_setting;
/* Register addresses have 32 bits. */
static USB_OTG_DeviceTypeDef &sim_usb = *(USB_OTG_DeviceTypeDef *)mmap(
    nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
PCD_HandleTypeDef hpcd_USB_OTG_HS = { (uintptr_t)&sim_usb };
HAL_StatusTypeDef HAL_PCD_DevConnect(PCD_HandleTypeDef *) { return HAL_OK; }
HAL_StatusTypeDef HAL_PCD_DevDisconnect(PCD_HandleTypeDef *) { return HAL_OK; }
struct Stopped { FaultLog_Part part; };
void FaultLog_PartFailed(FaultLog_Part part, FaultLog_Fault) { throw Stopped{ part }; }
void FaultLog_Add(FaultLog_Part p, FaultLog_Fault f, FaultLog_Action, uint32_t, uint32_t)
{ faults[p][f]++; }
uint32_t FaultLog_Total(void) { return 5U; }
bool FaultLog_Get(uint32_t age, FaultLog_Entry *e)
{ memset(e, 0, sizeof(*e)); e->number = 5U - age; return true; }
bool Health_IsRestarting(void) { return false; }
bool Health_SendingAllowed(void) { return sending_allowed; }
void Health_RequestRestart(FaultLog_Reset reason) { restart_reason = reason; }
static bool hyperram_errors;
void Health_HyperRamError(FaultLog_Fault, uint32_t) { CHECK(hyperram_errors); }
void Health_FeedWatchdog(void) {}
void Health_GetVersion(Health_Version *v) { memset(v, 0, sizeof(*v)); v->magic = HEALTH_VERSION_MAGIC; }
void Health_GetStatus(Health_Status *s) { memset(s, 0, sizeof(*s)); s->magic = HEALTH_STATUS_MAGIC; }
void Clock_Set(const Clock_Setting *s) { clock_setting = *s; }

void GS_USB_Stats_Init(void) {}
void GS_USB_Stats_RecordTransferStarted(void) {}
void GS_USB_Stats_RecordTransferCompleted(uint32_t) {}
void GS_USB_Stats_RecordEndpointIdle(void) {}
void GS_USB_Stats_SnapshotAndReset(GS_USB_PerfStats *s) { memset(s, 0, sizeof(*s)); }
uint32_t GS_USB_Stats_CyclesToMicroseconds(uint32_t c) { return c; }
#if TEST_HYPERRAM
static std::vector<uint8_t> hyperram(BA2_HYPERRAM_SIZE_BYTES);
static uint64_t dma_done_at;
bool HyperRAM_DMA_Write(uint32_t a, const void *d, uint32_t s)
{ memcpy(&hyperram[a], d, s); dma_done_at = now_us + s / 24U; return true; }
bool HyperRAM_DMA_Read(uint32_t a, void *d, uint32_t s)
{ memcpy(d, &hyperram[a], s); dma_done_at = now_us + s / 24U; return true; }
bool HyperRAM_DMA_Busy(void) { Sim_Tick(); return now_us < dma_done_at; }
bool HyperRAM_DMA_LastOk(void) { return true; }
uint32_t HyperRAM_DMA_GetErrors(void) { return 0U; }
SD_LoggerState SD_Logger_GetState(void) { return SD_LOGGER_IDLE; }
const char *SD_Logger_StateName(void) { return "idle"; }
uint32_t SD_Logger_GetWrittenKiB(void) { return 0U; }
uint32_t SD_Logger_GetAndResetMaxWriteMs(void) { return 0U; }
#endif

/* ---- CAN frames, controllers and the bus ---- */
struct Msg
{
  uint32_t id = 0; uint8_t dlc = 0, flags = 0; uint8_t data[64] = {};
  bool operator==(const Msg &o) const
  { return id == o.id && dlc == o.dlc && flags == o.flags && !memcmp(data, o.data, 64); }
};
enum { EXT = 1, RTR = 2, FD = 4, BRS = 8, ESI = 16 };
static uint32_t Length(uint8_t dlc, uint8_t flags)
{
  static const uint8_t n[] = { 0,1,2,3,4,5,6,7,8,12,16,20,24,32,48,64 };
  if (flags & RTR) { return 0; }
  return (flags & FD) ? n[dlc] : (dlc > 8 ? 8 : dlc);
}

struct Buf { bool pending = false, cancel = false; };
struct SimCan
{
  FDCAN_GlobalTypeDef regs;
  FDCAN_HandleTypeDef *h = nullptr;
  bool ready = false, busy = false, init = true, normal = false, fd = false, tdc = false;
  uint64_t started = 0;
  uint32_t *rx_ram = nullptr; uint32_t rx_get = 0, rx_fill = 0;
  Buf buf[6]; uint32_t tx_get = 0, tx_fill = 0;      /* transmit FIFO */
  uint32_t *tx_ram = nullptr, *event_ram = nullptr; uint32_t ev_get = 0, ev_fill = 0;
  /* What the controller reads from a transmit buffer when it sends it. */
  Msg Tx(uint32_t i) const
  {
    const uint32_t *e = tx_ram + i * 18U; Msg m;
    m.flags = ((e[0] & FDCAN_EXTENDED_ID) ? EXT : 0) | ((e[0] & FDCAN_REMOTE_FRAME) ? RTR : 0) |
              ((e[0] & FDCAN_ESI_PASSIVE) ? ESI : 0) | ((e[1] & FDCAN_FD_CAN) ? FD : 0) |
              ((e[1] & FDCAN_BRS_ON) ? BRS : 0);
    m.id = (m.flags & EXT) ? e[0] & 0x1FFFFFFFU : (e[0] >> 18) & 0x7FFU;
    m.dlc = (uint8_t)(e[1] >> 16) & 15U;
    memcpy(m.data, &e[2], Length(m.dlc, m.flags));
    return m;
  }
  uint32_t ir = 0, tec = 0, lec = 0; bool overrun = false;
  bool Active() const { return busy && !init; }
};
static SimCan can[2];                /* gs channel 0 = J4, 1 = J5 */
struct Expected { Msg msg; bool own; uint64_t start; };
static std::vector<Expected> played[2];      /* by the playback */
static std::vector<Expected> bus_seen[2];   /* what each channel must report */
static std::vector<Msg> bus_log;
static std::deque<Msg> ecu_tx;       /* third node on the bus */
static std::vector<Msg> ecu_got;
static bool ecu_on = true;
static uint32_t fail_frames;         /* bus errors to come, 32 = bus-off */
static uint32_t tec, attempts;
static int sender = -1;              /* 0, 1 = BA2, 2 = ECU */
static uint64_t frame_start, frame_end;

enum { R_RXF0S, R_RXF0A, R_TXEFS, R_TXBCR, R_TXBRP, R_CCCR, R_IR, R_PSR, R_ECR, R_TXEFA, R_TXFQS, R_TXBAR };
Reg::operator uint32_t() const
{
  Sim_Tick();
  switch (kind)
  {
    case R_RXF0S: return can->rx_fill | (can->rx_get << 8) | (can->overrun ? FDCAN_RXF0S_RF0L : 0U);
    case R_IR: return can->ir;
    case R_PSR: { uint32_t v = can->lec | (can->tec >= 96 ? FDCAN_PSR_EW : 0U) |
      (can->tec >= 128 ? FDCAN_PSR_EP : 0U) | (can->tec >= 256 ? FDCAN_PSR_BO : 0U);
      can->lec = 7; return v; }
    case R_ECR: return can->tec & 0xFFU;
    case R_TXEFS: return can->ev_fill | (can->ev_get << 8);
    case R_TXFQS: return (6U - can->tx_fill) | (can->tx_get << 8) | (((can->tx_get + can->tx_fill) % 6U) << 16);
    case R_TXBRP: { uint32_t v = 0;
      for (int i = 0; i < 6; i++) { v |= can->buf[i].pending ? 1U << i : 0U; } return v; }
    case R_CCCR:
      return (can->init || now_us < can->started + 3U) ? 1U : 0U;   /* clock domains */
    default: return 0U;
  }
}
void Reg::operator=(uint32_t v)
{
  if (kind == R_RXF0A)
  { CHECK(v == can->rx_get && can->rx_fill); can->rx_get = (v + 1) % 64; can->rx_fill--; }
  /* the error flag comes back until PSR has been read */
  if (kind == R_IR) { can->ir &= ~v; if (can->lec != 0 && can->lec != 7) { can->ir |= FDCAN_IR_PEA; } if (v & FDCAN_IR_RF0L) { can->overrun = false; } }
  if (kind == R_TXEFA)
  { CHECK(v == can->ev_get && can->ev_fill); can->ev_get = (v + 1) % 6; can->ev_fill--; }
  if (kind == R_TXBAR)
  {
    uint32_t put = (can->tx_get + can->tx_fill) % 6;
    CHECK(can->busy && !can->init && can->normal && can->tx_fill < 6 && v == 1U << put);
    CHECK(can->tx_ram[put * 18U + 1U] & FDCAN_STORE_TX_EVENTS);
    CHECK(can->fd || !(can->tx_ram[put * 18U + 1U] & FDCAN_FD_CAN));
    can->buf[put].pending = true; can->buf[put].cancel = false; can->tx_fill++;
  }
  if (kind == R_TXBCR)
  {
    for (uint32_t i = 0; i < 6; i++)   /* on the bus: this attempt is the last */
    {
      bool on_bus = sender >= 0 && sender < 2 && &::can[sender] == can && i == can->tx_get;
      if ((v & (1U << i)) && can->buf[i].pending)
      { can->buf[i].cancel = on_bus; can->buf[i].pending = on_bus; }
    }
  }
}
static SimCan *Can(FDCAN_HandleTypeDef *h) { return h == &hfdcan3 ? &can[0] : &can[1]; }
HAL_StatusTypeDef HAL_FDCAN_Init(FDCAN_HandleTypeDef *h)
{
  SimCan *c = Can(h);
  CHECK(!c->busy);
  if (h->Init.TxFifoQueueElmtsNbr)
  {
    CHECK(h->Init.TxFifoQueueElmtsNbr == 6 && h->Init.TxEventsNbr == 6);
    CHECK(h->Init.TxElmtSize == FDCAN_DATA_BYTES_64);
  }
  c->ready = true; c->normal = h->Init.Mode == FDCAN_MODE_NORMAL; c->tdc = false;
  c->fd = h->Init.FrameFormat == FDCAN_FRAME_FD_BRS;
  if (c->normal) { CHECK(h->Init.AutoRetransmission == ENABLE); }
  c->rx_get = c->rx_fill = 0; c->ev_get = c->ev_fill = 0;
  h->msgRam.TxEventFIFOSA = (uint32_t)(uintptr_t)c->event_ram;
  h->msgRam.TxFIFOQSA = (uint32_t)(uintptr_t)c->tx_ram;
  h->msgRam.RxFIFO0SA = (uint32_t)(uintptr_t)c->rx_ram;
  return HAL_OK;
}
HAL_StatusTypeDef HAL_FDCAN_DeInit(FDCAN_HandleTypeDef *h) { Can(h)->ready = false; return HAL_OK; }
/* Only this clears the error counters. The other channel must not run. */
void SimFdcanReset(void)
{ for (SimCan &c : can) { CHECK(!c.busy); c.ready = false; c.tec = c.ir = 0; } }
HAL_StatusTypeDef HAL_FDCAN_Start(FDCAN_HandleTypeDef *h)
{
  SimCan *c = Can(h);
  CHECK(c->ready && !c->busy);
  if (c->normal && c->fd && h->Init.DataPrescaler <= 2U) { CHECK(c->tdc); }
  c->busy = true; c->init = false; c->started = now_us; c->rx_get = c->rx_fill = 0;
  c->ev_get = c->ev_fill = 0; c->tx_get = c->tx_fill = 0; c->ir = 0; c->lec = 7; c->overrun = false;
  for (Buf &b : c->buf) { b.pending = b.cancel = false; }
  return HAL_OK;
}
HAL_StatusTypeDef HAL_FDCAN_Stop(FDCAN_HandleTypeDef *h)
{
  SimCan *c = Can(h);
  CHECK(c->busy);
  CHECK(!(sender >= 0 && sender < 2 && &can[sender] == c));   /* would cut a frame */
  c->busy = false; c->init = true;
  return HAL_OK;
}
HAL_StatusTypeDef HAL_FDCAN_ConfigTxDelayCompensation(FDCAN_HandleTypeDef *h, uint32_t o, uint32_t)
{ CHECK(!Can(h)->busy && o == h->Init.DataPrescaler * h->Init.DataTimeSeg1 && o < 128U); return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_EnableTxDelayCompensation(FDCAN_HandleTypeDef *h)
{ CHECK(!Can(h)->busy); Can(h)->tdc = true; return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_DisableTxDelayCompensation(FDCAN_HandleTypeDef *h)
{ Can(h)->tdc = false; return HAL_OK; }
HAL_StatusTypeDef HAL_FDCAN_AddMessageToTxFifoQ(FDCAN_HandleTypeDef *h,
                                                const FDCAN_TxHeaderTypeDef *t, const uint8_t *d)
{
  SimCan *c = Can(h);
  uint32_t put = (c->tx_get + c->tx_fill) % 6;
  uint32_t *e = c->tx_ram + put * 18U;
  CHECK(c->busy && c->normal && !in_irq);
  if (c->tx_fill == 6) { return HAL_ERROR; }
  CHECK(t->TxEventFifoControl == FDCAN_STORE_TX_EVENTS);
  CHECK(c->fd || t->FDFormat == FDCAN_CLASSIC_CAN);
  e[0] = (t->IdType ? t->Identifier : t->Identifier << 18) | t->IdType | t->TxFrameType |
         t->ErrorStateIndicator;
  e[1] = (t->MessageMarker << 24) | t->TxEventFifoControl | t->FDFormat | t->BitRateSwitch |
         (t->DataLength << 16);
  memcpy(&e[2], d, 64);
  Advance((uint32_t)rand() % 8U);            /* the HAL takes its time */
  *(&c->regs.TXBAR) = 1U << put;
  return HAL_OK;
}
static void SetTec(SimCan *c, uint32_t value)
{
  if ((c->tec >= 96) != (value >= 96)) { c->ir |= FDCAN_IR_EW; }
  if ((c->tec >= 128) != (value >= 128)) { c->ir |= FDCAN_IR_EP; }
  if ((c->tec >= 256) != (value >= 256)) { c->ir |= FDCAN_IR_BO; }
  c->tec = value;
}
static uint32_t overruns;
static bool Receive(SimCan *c, const Msg &m)
{
  uint32_t *e;
  if (c->rx_fill == 64) { CHECK(overruns != 0U); overruns++; c->overrun = true; return false; }
  e = c->rx_ram + ((c->rx_get + c->rx_fill) % 64) * 18;
  memset(e, 0xEE, 72);      /* old content behind the data */
  e[0] = ((m.flags & EXT) ? m.id | FDCAN_EXTENDED_ID : m.id << 18) |
         ((m.flags & RTR) ? FDCAN_REMOTE_FRAME : 0U) | ((m.flags & ESI) ? FDCAN_ESI_PASSIVE : 0U);
  e[1] = (uint16_t)frame_start | ((uint32_t)m.dlc << 16) | ((m.flags & BRS) ? FDCAN_BRS_ON : 0U) |
         ((m.flags & FD) ? FDCAN_FD_CAN : 0U);
  memcpy(&e[2], m.data, Length(m.dlc, m.flags));
  c->rx_fill++;
  return true;
}
static void BusStep(void)
{
  if (sender >= 0 && now_us >= frame_end)
  {
    int s = sender;
    Msg m = s == 2 ? ecu_tx.front() : can[s].Tx(can[s].tx_get);
    bool ack = false;
    sender = -1;
    attempts++;
    for (int i = 0; i < 2; i++) { ack |= i != s && can[i].Active() && can[i].normal; }
    ack |= s != 2 && ecu_on;
    if (fail_frames != 0U || !ack)
    {
      if (fail_frames != 0U)
      {
        fail_frames--;
        if (s != 2 && ++tec == 32U) { can[s].init = true; tec = 0; }   /* bus-off */
        for (int i = 0; i < 2; i++)
        { if (can[i].Active() || i == s) { can[i].ir |= FDCAN_IR_PEA; can[i].lec = 2; } }
        if (s != 2) { SetTec(&can[s], can[s].tec + 8U); can[s].lec = 4; }
      }
      else if (s != 2)               /* nobody acknowledges: passive at most */
      { SetTec(&can[s], can[s].tec < 128U ? can[s].tec + 8U : 128U); can[s].ir |= FDCAN_IR_PEA; can[s].lec = 3; }
      if (s != 2 && can[s].buf[can[s].tx_get].cancel)
      { can[s].buf[can[s].tx_get].pending = false; }
      frame_end = now_us + 3;
      return;
    }
    tec = 0;
    if (s != 2) { SetTec(&can[s], 0); }
    bus_log.push_back(m);
    for (int i = 0; i < 2; i++)
    {
      if (i == s || !can[i].Active()) { continue; }
      if (Receive(&can[i], m)) { bus_seen[i].push_back({ m, false, (uint32_t)frame_start }); }
    }
    if (s == 2) { ecu_tx.pop_front(); }
    else
    {
      SimCan *c = &can[s];
      uint32_t *e = c->event_ram + ((c->ev_get + c->ev_fill) % 6U) * 2U;
      bool by_play = (c->tx_ram[c->tx_get * 18U + 1U] >> 24) != 0U;
      CHECK(c->ev_fill < 6);
      c->ev_fill++; e[0] = 0U;
      e[1] = (uint16_t)frame_start | (c->tx_ram[c->tx_get * 18U + 1U] & 0xFF000000U);
      if (by_play) { played[s].push_back({ m, false, now_us - frame_end + frame_start }); }
      c->buf[c->tx_get].pending = false; c->tx_get = (c->tx_get + 1) % 6; c->tx_fill--;
      bus_seen[s].push_back({ m, !by_play, (uint32_t)frame_start });
      ecu_got.push_back(m);
    }
    frame_end = now_us + 3;
  }
  if (sender < 0 && now_us >= frame_end)
  {
    uint32_t best = 0xFFFFFFFFU;
    Msg next[3]; const Msg *m = nullptr;
    for (int i = 0; i < 3; i++)
    {
      const Msg *t = nullptr;
      if (i == 2) { t = (ecu_on && !ecu_tx.empty()) ? &ecu_tx.front() : nullptr; }
      else if (can[i].Active() && can[i].normal && can[i].tx_fill && can[i].buf[can[i].tx_get].pending)
      { next[i] = can[i].Tx(can[i].tx_get); t = &next[i]; }
      if (t == nullptr) { continue; }
      uint32_t prio = (t->flags & EXT) ? t->id : t->id << 18;
      if (prio < best) { best = prio; sender = i; m = t; }
    }
    if (m != nullptr)
    { frame_start = now_us; frame_end = now_us + 45 + Length(m->dlc, m->flags) * 3 / 2; }
  }
}

/* ---- USB and the PC (behaves like the Linux driver) ---- */
struct Fault { uint32_t id; uint8_t data[8]; size_t after; };
struct Host
{
  bool up = false, listen = false, times = false;
  std::deque<Msg> queue;            /* socket buffer                        */
  bool used[64] = {}; Msg slot[64]; /* frames without echo, 10 in Linux     */
  std::deque<uint32_t> open;        /* their echo IDs in order of sending   */
  std::vector<Expected> got;
  std::vector<Fault> errors;        /* error frames                         */
  bool berr = false;
  uint32_t state = 0, lost = 0;     /* as Linux and python/ba2 see them     */
  uint32_t echoes = 0;
};
static Host host[2];
static uint32_t max_open = 10;
static bool want_times = TEST_HYPERRAM;  /* Linux does when BA2 offers it */
static uint32_t clock_offset;            /* BA2's clock less the simulated one */
struct Out { uint8_t data[76]; uint32_t size; uint8_t channel; };
static std::deque<Out> out_queue;
static uint8_t *out_buffer; static uint32_t out_size, out_got; static uint64_t out_at;
static uint8_t *in_buffer; static uint32_t in_size; static uint64_t in_at;
static uint8_t *ep0_buffer;
/* The endpoint of the playback. */
static std::deque<std::vector<uint8_t>> play_queue;
static uint8_t *play_buffer; static uint64_t play_at; static uint32_t play_got;
static bool pc_reads = true, want_berr = false;
USBD_StatusTypeDef USBD_LL_Transmit(USBD_HandleTypeDef *, uint8_t ep, uint8_t *b, uint32_t n)
{
  CHECK(ep == GS_USB_IN_EP && in_buffer == nullptr);
  in_buffer = b; in_size = n; in_at = now_us + 8; return USBD_OK;
}
USBD_StatusTypeDef USBD_LL_PrepareReceive(USBD_HandleTypeDef *, uint8_t ep, uint8_t *b, uint32_t n)
{
  if (ep == GS_USB_PLAY_EP)
  { CHECK(play_buffer == nullptr && n == 512U); play_buffer = b; play_at = now_us + 12; return USBD_OK; }
  CHECK(out_buffer == nullptr && n >= 512U);   /* a packet can have 512 bytes */
  out_buffer = b; out_size = n; out_at = now_us + 3; return USBD_OK;
}
uint32_t USBD_LL_GetRxDataSize(USBD_HandleTypeDef *, uint8_t ep) { return ep == GS_USB_PLAY_EP ? play_got : out_got; }
USBD_StatusTypeDef USBD_CtlPrepareRx(USBD_HandleTypeDef *, uint8_t *b, uint32_t)
{ ep0_buffer = b; return USBD_OK; }

static void HostReceive(const GS_USB_HostFrame *f, uint32_t n)
{
  Msg m;
  CHECK(f->channel < 2);
  Host &h = host[f->channel];
  uint32_t size = (f->flags & GS_CAN_FLAG_FD) ? 76U : 20U, start = 0;
  if (h.up)
  {
    CHECK(n == size + (h.times ? 4U : 0U));
    if (h.times) { memcpy(&start, (const uint8_t *)f + size, 4); start -= clock_offset; }
  }
  m.flags = ((f->can_id & GS_CAN_EFF_FLAG) ? EXT : 0) | ((f->can_id & GS_CAN_RTR_FLAG) ? RTR : 0) |
            ((f->flags & GS_CAN_FLAG_FD) ? FD : 0) | ((f->flags & GS_CAN_FLAG_BRS) ? BRS : 0) |
            ((f->flags & GS_CAN_FLAG_ESI) ? ESI : 0);
  m.id = f->can_id & GS_CAN_EFF_MASK; m.dlc = f->can_dlc;
  memcpy(m.data, f->data, Length(m.dlc, m.flags));
  if (!h.up) { return; }
  if (f->can_id & GS_CAN_ERR_FLAG)
  {
    Fault e; uint32_t n_lost;
    CHECK(TEST_HYPERRAM && f->echo_id == GS_HOST_FRAME_ECHO_ID_RX && f->can_dlc == 8);
    e.id = f->can_id & ~GS_CAN_ERR_FLAG; memcpy(e.data, f->data, 8); e.after = h.got.size();
    CHECK(e.id & GS_CAN_ERR_CNT);
    CHECK((f->flags == GS_CAN_FLAG_OVERFLOW) == (e.id == GS_CAN_ERR_CNT));
    if (e.id == GS_CAN_ERR_CNT)
    { memcpy(&n_lost, &e.data[2], 4); CHECK(n_lost); h.lost += n_lost; }
    /* gs_update_state() of the Linux driver */
    if (e.id & GS_CAN_ERR_RESTARTED) { h.state = 0; }
    else if (e.id & GS_CAN_ERR_BUSOFF) { h.state = 3; }
    else if (e.id & GS_CAN_ERR_CRTL)
    { h.state = (e.data[1] & 0x30) ? 2 : (e.data[1] & 0x0C) ? 1 : 0; }
    CHECK(h.berr || !(e.id & GS_CAN_ERR_BUSERROR));
    h.errors.push_back(e);
    return;
  }
  if (f->echo_id != GS_HOST_FRAME_ECHO_ID_RX)
  {
    CHECK(f->echo_id < max_open && h.used[f->echo_id]);
    CHECK(h.open.front() == f->echo_id);
    CHECK(h.slot[f->echo_id] == m);
    h.used[f->echo_id] = false; h.open.pop_front(); h.echoes++;
  }
  h.got.push_back({ m, f->echo_id != GS_HOST_FRAME_ECHO_ID_RX, start });
}
static void SendOut(int ch, const Msg &m, uint32_t echo, uint32_t size)
{
  GS_USB_HostFrame f; Out o;
  memset(&f, 0, sizeof(f));
  f.echo_id = echo; f.channel = (uint8_t)ch; f.can_dlc = m.dlc;
  f.can_id = m.id | ((m.flags & EXT) ? GS_CAN_EFF_FLAG : 0) | ((m.flags & RTR) ? GS_CAN_RTR_FLAG : 0);
  f.flags = ((m.flags & FD) ? GS_CAN_FLAG_FD : 0) | ((m.flags & BRS) ? GS_CAN_FLAG_BRS : 0) |
            ((m.flags & ESI) ? GS_CAN_FLAG_ESI : 0);
  memcpy(f.data, m.data, 64);
  memcpy(o.data, &f, sizeof(f)); o.size = size; o.channel = (uint8_t)ch;
  out_queue.push_back(o);
}
static void HostStep(void)
{
  for (int ch = 0; ch < 2; ch++)
  {
    Host &h = host[ch];
    while (h.up && !h.listen && !h.queue.empty() && h.open.size() < max_open)
    {
      uint32_t e = 0;
      while (h.used[e]) { e++; }
      h.used[e] = true; h.slot[e] = h.queue.front(); h.open.push_back(e);
      SendOut(ch, h.queue.front(), e, can[ch].h->Init.FrameFormat ? 76 : 20);
      h.queue.pop_front();
    }
  }
}
static void Interrupts(void)
{
  if (sim_primask != 0U || in_irq) { return; }
  in_irq = true;
  if (in_buffer != nullptr && now_us >= in_at && pc_reads)
  {
    GS_USB_TimedHostFrame f;
    CHECK(in_size <= sizeof(f));
    memcpy(&f, in_buffer, in_size);
    in_buffer = nullptr;
    HostReceive(&f.frame, in_size);
    USBD_GS_USB.DataIn(&hUsbDeviceHS, 1);
  }
  if (out_buffer != nullptr && now_us >= out_at && !out_queue.empty())
  {
    memcpy(out_buffer, out_queue.front().data, out_queue.front().size);
    out_got = out_queue.front().size; out_buffer = nullptr;
    out_queue.pop_front();
    USBD_GS_USB.DataOut(&hUsbDeviceHS, 1);
  }
  if (play_buffer != nullptr && now_us >= play_at && !play_queue.empty())
  {
    play_got = (uint32_t)play_queue.front().size();
    memcpy(play_buffer, play_queue.front().data(), play_got);
    play_buffer = nullptr; play_queue.pop_front();
    USBD_GS_USB.DataOut(&hUsbDeviceHS, GS_USB_PLAY_EP);
  }
  in_irq = false;
}
/* The timer interrupt comes before everything else. */
static void TimerInterrupt(void)
{
#if BA2_CAN_PLAYBACK
  if (in_tim3 || !sim_tim3_on || sim_primask != 0U) { return; }
  while (sim_tim3_pending || (sim_tim3.SR.v & sim_tim3.DIER & TIM_SR_CC1IF))
  {
    bool before = in_irq;
    sim_tim3_pending = false; in_irq = in_tim3 = true;
    TIM3_IRQHandler();
    in_irq = before; in_tim3 = false;
  }
#endif
}
static void Pass(void)
{
  now_us++; BusStep();
  if ((uint16_t)now_us == sim_tim3.CCR1) { sim_tim3.SR.v |= TIM_SR_CC1IF; }
}
static void Advance(uint32_t us)
{ while (us-- != 0U) { Pass(); HostStep(); TimerInterrupt(); Interrupts(); TimerInterrupt(); } }

static uint8_t Control(uint8_t request, int ch, const void *data, uint16_t n)
{
  USBD_SetupReqTypedef r = { 0x41, request, (uint16_t)ch, 0, n };
  uint8_t rc;
  in_irq = true; ep0_buffer = nullptr;
  CHECK(USBD_GS_USB.Setup(&hUsbDeviceHS, &r) == USBD_OK && ep0_buffer != nullptr);
  memcpy(ep0_buffer, data, n);
  rc = USBD_GS_USB.EP0_RxReady(&hUsbDeviceHS);
  in_irq = false;
  return rc;
}

/* ---- main loop and helpers ---- */
static void Loop(void)
{
  CAN_Sniffer_Process(); GS_USB_App_Task();
#if TEST_HYPERRAM
  CAN_Buffers_Service();
#endif
  Advance((rand() % 200 == 0) ? 300U : (uint32_t)(rand() % 12));
}
static void Run(uint32_t ms) { uint64_t end = now_us + ms * 1000ULL; while (now_us < end) { Loop(); } }

static uint8_t Up(int ch, bool fd, bool listen = false)
{
  GS_USB_BitTiming n = { 0, 69, 10, 10, 1 }, d = { 0, 12, 3, 3, 1 };
  GS_USB_Mode m = { GS_CAN_MODE_START, (uint32_t)((fd ? GS_CAN_MODE_FD : 0U) |
                    (listen ? GS_CAN_MODE_LISTEN_ONLY : 0U) |
                    (want_berr ? GS_CAN_MODE_BERR_REPORTING : 0U) |
                    (want_times ? GS_CAN_MODE_HW_TIMESTAMP : 0U)) };
  uint8_t rc;
  CHECK(Control(GS_USB_BREQ_BITTIMING, ch, &n, sizeof(n)) == USBD_OK);
  if (fd) { CHECK(Control(GS_USB_BREQ_DATA_BITTIMING, ch, &d, sizeof(d)) == USBD_OK); }
  rc = Control(GS_USB_BREQ_MODE, ch, &m, sizeof(m));
  if (rc == USBD_OK) { host[ch] = Host(); host[ch].up = true; host[ch].listen = listen; host[ch].times = want_times; host[ch].berr = want_berr; }
  return rc;
}
static void Down(int ch)
{
  GS_USB_Mode m = { GS_CAN_MODE_RESET, 0 };
  std::deque<Out> keep;
  host[ch] = Host();                       /* Linux cancels its transfers first */
  for (Out &o : out_queue) { if (o.channel != ch) { keep.push_back(o); } }
  out_queue = keep;
  CHECK(Control(GS_USB_BREQ_MODE, ch, &m, sizeof(m)) == USBD_OK);
}
static uint32_t counter;
static Msg Next(bool fd, uint32_t base)
{
  Msg m;
  uint32_t kind = (uint32_t)rand() % 8U;
  m.flags = (rand() % 2) ? EXT : 0;
  if (fd && kind < 5U) { m.flags |= FD | (kind < 4U ? BRS : 0) | (kind == 0U ? ESI : 0); }
  else if (kind == 7U) { m.flags |= RTR; }
  m.dlc = (uint8_t)(rand() % ((m.flags & FD) ? 16 : 9));
  m.id = (base + counter % 64U) << ((m.flags & EXT) ? 12 : 0);
  for (uint32_t i = 0; i < Length(m.dlc, m.flags); i++) { m.data[i] = (uint8_t)(counter >> (i % 4 * 8)) + (uint8_t)i; }
  counter++;
  return m;
}
static void Forget(void)
{ played[0].clear(); played[1].clear(); bus_seen[0].clear(); bus_seen[1].clear(); bus_log.clear(); ecu_got.clear(); }
/* The PC has exactly the frames of the bus, in that order. */
static void CheckStream(int ch, size_t own)
{
  size_t echoes = 0;
  if (host[ch].got.size() != bus_seen[ch].size())
  { printf("J%d: PC got %zu frames, bus had %zu, open %zu, queued %zu\n", 4 + ch, host[ch].got.size(),
           bus_seen[ch].size(), host[ch].open.size(), host[ch].queue.size()); }
  CHECK(host[ch].got.size() == bus_seen[ch].size());
  for (size_t i = 0; i < bus_seen[ch].size(); i++)
  {
    CHECK(host[ch].got[i].own == bus_seen[ch][i].own);
    CHECK(host[ch].got[i].msg == bus_seen[ch][i].msg);
    if (host[ch].times) { CHECK(host[ch].got[i].start == (uint32_t)bus_seen[ch][i].start); }
    echoes += bus_seen[ch][i].own;
  }
  CHECK(echoes == own && host[ch].open.empty() && host[ch].queue.empty());
}
static CAN_TxStats Stats(int ch)
{
  CAN_TxStats s = {};
#if TEST_CAN_TX
  CAN_Tx_GetStats(ch == 0 ? CAN_SNIFFER_CHANNEL_2 : CAN_SNIFFER_CHANNEL_1, &s);
#else
  (void)ch;
#endif
  return s;
}

/* ---- tests ---- */
static uint8_t *ctl_data; static uint32_t ctl_size;
static uint8_t Ask(uint8_t type, uint8_t request, uint16_t value, uint16_t n)
{
  USBD_SetupReqTypedef r = { type, request, value, 0, n };
  ctl_size = 0; ep0_buffer = nullptr; sim_stalled = false;
  uint8_t rc = USBD_GS_USB.Setup(&hUsbDeviceHS, &r);
  return sim_stalled ? (uint8_t)USBD_FAIL : rc;
}
#if TEST_CAN_TX
static uint32_t GetState(int ch)
{
  uint32_t v[3];
  CHECK(Ask(0xC1, GS_USB_BREQ_GET_STATE, (uint16_t)ch, 12) == USBD_OK && ctl_size == 12U);
  memcpy(v, ctl_data, 12); return v[0];
}
#endif
const uint8_t *GS_WinUsb_DescriptorSet(uint8_t, uint16_t *) { return nullptr; }
int USBD_CtlSendData(USBD_HandleTypeDef *, uint8_t *b, uint32_t n)
{ ctl_data = b; ctl_size = n; return USBD_OK; }
/* What the PC finds out when it opens BA2: are there times, and what time is it. */
static void TestClock(void)
{
  USBD_SetupReqTypedef r = { 0xC1, GS_USB_BREQ_BT_CONST, 0, 0, 40 };
  uint32_t v;
  CHECK(USBD_GS_USB.Setup(&hUsbDeviceHS, &r) == USBD_OK && ctl_size == 40U);
  memcpy(&v, ctl_data, 4);
  CHECK(((v & GS_CAN_FEATURE_HW_TIMESTAMP) != 0U) == (TEST_HYPERRAM != 0));
  r.bRequest = GS_USB_BREQ_TIMESTAMP; r.wLength = 4; in_irq = true;   /* time stands still */
  CHECK((USBD_GS_USB.Setup(&hUsbDeviceHS, &r) == USBD_OK) == (TEST_HYPERRAM != 0));
  in_irq = false;
#if TEST_HYPERRAM
  CHECK(ctl_size == 4U);
  memcpy(&v, ctl_data, 4); clock_offset = v - (uint32_t)now_us;
  CHECK((clock_offset & 0xFFFFU) == 0U);     /* the 16-bit stamps fit to it */
#endif
}

static void TestHealthRequests(void)
{
  Clock_Setting t = { 1798761600000000ULL, 60, 0 }; uint32_t v;
  CHECK(Ask(0xC0, GS_USB_BA2_VERSION, 0, 512) == USBD_OK && ctl_size == sizeof(Health_Version));
  memcpy(&v, ctl_data, 4); CHECK(v == HEALTH_VERSION_MAGIC);
  CHECK(Ask(0xC0, GS_USB_BA2_HEALTH, 0, 512) == USBD_OK && ctl_size == sizeof(Health_Status));
  memcpy(&v, ctl_data, 4); CHECK(v == HEALTH_STATUS_MAGIC);
  CHECK(Ask(0xC0, GS_USB_BA2_ERRORS, 3, 256) == USBD_OK && ctl_size == 64U);
  memcpy(&v, ctl_data, 4); CHECK(v == 2U);
  CHECK(Ask(0xC0, GS_USB_BA2_ERRORS, 9, 256) == USBD_OK && ctl_size == 0U);
  CHECK(Ask(0x40, GS_USB_BA2_RESTART, 1, 0) != USBD_OK && restart_reason == 0U);
  CHECK(Ask(0x40, GS_USB_BA2_RESTART, GS_USB_RESTART_KEY, 0) == USBD_OK);
  CHECK(restart_reason == RESET_COMMAND_USB);
  CHECK(Ask(0x40, GS_USB_BA2_TIME, 0, sizeof(t)) == USBD_OK && ep0_buffer != nullptr);
  memcpy(ep0_buffer, &t, sizeof(t));
  CHECK(USBD_GS_USB.EP0_RxReady(&hUsbDeviceHS) == USBD_OK && clock_setting.utc_us == t.utc_us);
  printf("version, status, errors, restart and time requests\n");
}

/* No start of frame from the PC any more: the development build stops. */
static void TestUsbDead(void)
{
  int seconds = 0;
  for (int i = 0; i < 10; i++) { sim_usb.DSTS += 0x100U; GS_USB_App_Supervise(); }
  CHECK(faults[PART_USB][FAULT_USB_DEAD] == 0U);
  try { for (; seconds < 10; seconds++) { GS_USB_App_Supervise(); } }
  catch (const Stopped &s) { CHECK(s.part == PART_USB); }
  CHECK(seconds == 3 && faults[PART_USB][FAULT_USB_DEAD] == 1U);
  printf("USB without a sign of life: found after 4 s\n");
}

#if TEST_CAN_TX && TEST_HYPERRAM
/* The main loop is away for so long that the receive FIFOs run over. */
static void TestLoss(void)
{
  Up(0, true); Up(1, true); Run(2); Forget(); overruns = 1;
  for (int i = 0; i < 4000; i++) { ecu_tx.push_back(Next(true, 0x140)); }
  Run(20);
  size_t first = bus_seen[0].size();
  Advance(15000);
  CHECK(overruns > 50U);
  Run(400);
  CheckStream(0, 0); CheckStream(1, 0);
  for (int c = 0; c < 2; c++)
  {
    CHECK(host[c].lost >= 1U && host[c].lost < overruns && host[c].errors.size() >= 1U);
    printf("  J%d: first loss about frame %zu, told after %zu, %zu messages, %u lost\n", 4 + c, first + 64,
           host[c].errors[0].after, host[c].errors.size(), host[c].lost);
    CHECK(host[c].errors[0].after >= first && host[c].errors[0].after < first + 200U);
  }
  overruns = 0; Down(0); Down(1); Run(2);
  printf("receive FIFO full: the PC is told at the right place\n");
}

/* Too hot: nothing is sent, but the PC gets its echoes. */
static void TestSendingOff(void)
{
  uint32_t rejected = Stats(0).rejected;
  Up(0, true); Run(2); Forget(); sending_allowed = false;
  for (int i = 0; i < 40; i++) { host[0].queue.push_back(Next(true, 0x100)); }
  Run(20); CHECK(bus_log.empty() && Stats(0).rejected > rejected);
  sending_allowed = true; Down(0); Run(2);
  printf("sending switched off: nothing on the bus\n");
}

/* Pauses from 0 to 200 ms: many turns of the 16-bit stamps between two frames. */
static void TestSparse(void)
{
  Up(0, true); Up(1, true); Run(2); Forget();
  for (int i = 0; i < 300; i++)
  {
    int who = rand() % 3;
    if (who == 2) { ecu_tx.push_back(Next(true, 0x140)); }
    else { host[who].queue.push_back(Next(true, who ? 0x180 : 0x100)); }
    Run((uint32_t)(rand() % 4 == 0 ? rand() % 200 : rand() % 25));
  }
  Run(5); size_t own[2] = {};
  for (int c = 0; c < 2; c++) { for (const Expected &e : bus_seen[c]) { own[c] += e.own; } }
  CheckStream(0, own[0]); CheckStream(1, own[1]);
  Down(0); Down(1); Run(2);
  printf("single frames with pauses up to 200 ms: times exact\n");
}
#endif

#if TEST_CAN_TX
static void TestTraffic(bool fd, int frames)
{
  Up(0, fd); Up(1, fd); Run(2); Forget();
  std::vector<Msg> sent;
  for (int i = 0; i < frames; i++)
  {
    host[0].queue.push_back(Next(fd, 0x100)); sent.push_back(host[0].queue.back());
    host[1].queue.push_back(Next(fd, 0x180));
    ecu_tx.push_back(Next(fd, 0x140));
  }
  Run((uint32_t)frames / 2U + 50U);
  CHECK(bus_log.size() == 3U * (size_t)frames);
  CheckStream(0, (size_t)frames); CheckStream(1, (size_t)frames);
  size_t n = 0;                    /* order of the PC kept on the bus */
  for (const Expected &e : bus_seen[0]) { if (e.own) { CHECK(e.msg == sent[n++]); } }
  Down(0); Down(1); Run(2);
  printf("both channels and an ECU at once, %s: %d frames each, streams exact\n",
         fd ? "CAN FD" : "classic", frames);
}

static void TestNoAcknowledge(void)
{
  uint32_t busoff = Stats(0).bus_off;
  ecu_on = false; Up(0, true); Run(2); Forget(); attempts = 0;
  for (int i = 0; i < 30; i++) { host[0].queue.push_back(Next(true, 0x100)); }
  Run(200);
  CHECK(attempts > 100U && host[0].echoes == 0U && host[0].open.size() == 10U);
  if (TEST_HYPERRAM) { CHECK(host[0].state == 2 && host[0].errors.size() == 2U && GetState(0) == 2); }
  CHECK(faults[PART_CAN_J4][FAULT_NOT_SENT] == 0U); Run(1000);
  CHECK(faults[PART_CAN_J4][FAULT_NOT_SENT] == 1U); Run(1500);
  CHECK(faults[PART_CAN_J4][FAULT_NOT_SENT] == 1U);
  Up(1, true); Run(50);            /* J5 acknowledges now */
  CheckStream(0, 30); CheckStream(1, 0);
  CHECK(host[0].state == 0 && GetState(0) == 0 && host[1].errors.empty());
  CHECK(Stats(0).bus_off == busoff);
  Down(0); Down(1); Run(2); ecu_on = true;
  printf("no echo without acknowledge, sent once another node is there\n");
}

static void TestBusOff(void)
{
  uint32_t before = Stats(0).bus_off;
#if TEST_HYPERRAM
  uint32_t errors = CAN_Sniffer_GetChannelBusErrorCount(CAN_SNIFFER_CHANNEL_1);
#endif
  Up(0, true); want_berr = true; Up(1, true); want_berr = false; Run(2); Forget();
  for (int i = 0; i < 2000; i++) { host[0].queue.push_back(Next(true, 0x100)); }
  for (int i = 0; i < 4; i++) { Run(5); fail_frames = 32U; Run(130); }
  Run(250);
  CheckStream(0, 2000);
  CHECK(host[1].got.size() == 2000U);
  CHECK(Stats(0).bus_off == before + 4U);
  CHECK(faults[PART_CAN_J4][FAULT_BUS_OFF] == 4U);
#if TEST_HYPERRAM
  errors = CAN_Sniffer_GetChannelBusErrorCount(CAN_SNIFFER_CHANNEL_1) - errors;
  printf("  %u of %u bus errors counted\n", errors, 4U * 32U);
  CHECK(errors <= 4U * 32U && errors > 110U);   /* two in one pass count once */
#endif
#if TEST_HYPERRAM
  uint32_t off = 0, back = 0, single = 0;
  for (const Fault &f : host[0].errors)
  { off += !!(f.id & GS_CAN_ERR_BUSOFF); back += !!(f.id & GS_CAN_ERR_RESTARTED); }
  for (const Fault &f : host[1].errors) { single += !!(f.id & GS_CAN_ERR_BUSERROR); }
  CHECK(off == 4U && back == 4U && host[0].state == 0 && single >= 4U);
#endif
  Down(0); Down(1); Run(2);
  printf("bus-off 4 times: every frame sent once, in order\n");
}

static void TestRestart(void)
{
  for (int round = 0; round < 300; round++)
  {
    /* Frames are stuck when the channel is closed. */
    ecu_on = false;
    Up(0, true); Forget();
    int old = rand() % 30;
    for (int i = 0; i < old; i++) { host[0].queue.push_back(Next(true, 0x100)); }
    if (rand() % 2) { Run(1); }
    Down(0);
    if (rand() % 2) { Run(1); }     /* or stop and start in one main loop */
    /* On the wire before the main loop has carried out the start. */
    Up(0, true);
    for (int i = 0; i < 25; i++) { host[0].queue.push_back(Next(true, 0x200)); }
    Advance((uint32_t)rand() % 40U);
    Run(2);
    CHECK(bus_log.empty());
    ecu_on = true; Run(8);
    CHECK(ecu_got.size() == 25U);
    for (const Msg &m : ecu_got) { CHECK((m.id >> ((m.flags & EXT) ? 12 : 0)) >= 0x200U); }
    CHECK(host[0].echoes == 25U && host[0].open.empty());
    Down(0); Run(1);
  }
  printf("300 restarts with waiting frames: none sent late, none lost\n");
}

static void TestManyOpen(void)
{
  /* A driver without the limit of 10: the endpoint must hold it back. */
  max_open = 60; Up(0, true); Up(1, true); Run(2); Forget();
  for (int i = 0; i < 500; i++)
  { host[0].queue.push_back(Next(true, 0x100)); host[1].queue.push_back(Next(true, 0x180)); }
  Run(300);
  CheckStream(0, 500); CheckStream(1, 500);
  /* Closed while a frame waits in front of the full ring. */
  ecu_on = false; Down(1); Run(2);
  for (int i = 0; i < 60; i++) { host[0].queue.push_back(Next(true, 0x100)); }
  Run(5); Down(0); Up(0, true); Forget();
  for (int i = 0; i < 60; i++) { host[0].queue.push_back(Next(true, 0x200)); }
  Run(2); ecu_on = true; Run(50);
  CheckStream(0, 60);
  Down(0); Run(2); max_open = 10;
  printf("60 open frames per channel: PC is held back, nothing lost\n");
}

static void TestRejected(void)
{
  uint32_t before;
  Msg fd_frame; fd_frame.flags = FD | BRS; fd_frame.dlc = 15; fd_frame.id = 1;
  Msg good; good.id = 0x123; good.dlc = 4;
  Up(0, false); Run(2); Forget(); before = Stats(0).rejected;
  for (int i = 0; i < 40; i++) { SendOut(0, fd_frame, 5, 76); }     /* FD on a classic channel */
  Msg bad = good; bad.dlc = 16; SendOut(0, bad, 5, 20);
  bad = good; bad.flags = FD | RTR; SendOut(0, bad, 5, 76);
  SendOut(0, good, 5, 14);                                          /* data cut off */
  SendOut(0, good, 5, 3);                                           /* no header    */
  SendOut(7, good, 5, 20);                                          /* no channel   */
  SendOut(1, good, 5, 20);                                          /* not open     */
  for (int i = 0; i < 40; i++) { host[0].queue.push_back(Next(false, 0x100)); }
  Run(30);
  CheckStream(0, 40);
  CHECK(Stats(0).rejected == before + 43U);
  GS_USB_Mode loop = { GS_CAN_MODE_START, 1U << 1 };
  CHECK(Control(GS_USB_BREQ_MODE, 1, &loop, sizeof(loop)) != USBD_OK);
  Down(0); Run(2);
  printf("frames that can't be sent: no echo, counted, the others go through\n");
}

#endif

/* What an earlier session did to the error counters is not told again. */
static void TestOldCounters(void)
{
  uint8_t t, r;
  can[0].tec = 200; can[1].tec = 200;
  Up(1, true, true); Run(20);                    /* the other is off: cleared */
  CHECK(can[0].tec == 0 && can[1].tec == 0);
  CHECK(CAN_Sniffer_GetBusState(CAN_SNIFFER_CHANNEL_1, &t, &r) == CAN_BUS_ACTIVE);
  can[0].tec = 200;
  Up(0, true, true); Run(20);
  CHECK(can[0].tec == 200);
#if TEST_HYPERRAM
  CHECK(CAN_Sniffer_GetBusState(CAN_SNIFFER_CHANNEL_2, &t, &r) == CAN_BUS_ACTIVE);
  CHECK(host[0].errors.empty());
  can[0].tec = 130; can[0].ir |= FDCAN_IR_EP; Run(20);       /* but news is */
  CHECK(CAN_Sniffer_GetBusState(CAN_SNIFFER_CHANNEL_2, &t, &r) == CAN_BUS_PASSIVE && t == 0U);
#endif
  Down(0); Down(1); Run(2); can[0].tec = 0;
  printf("error counters of an earlier session: not told\n");
}

static void TestListenOnly(void)
{
  uint32_t sent = Stats(0).sent;
  Up(0, true, true); Up(1, true, true); ecu_on = true; Run(2); Forget(); attempts = 0;
  Msg m; m.id = 0x55; m.dlc = 8;
  for (int i = 0; i < 30; i++) { SendOut(0, m, 0, 76); ecu_tx.push_back(Next(true, 0x140)); }
  Run(30);
  CHECK(attempts > 30U && bus_log.empty());     /* nobody acknowledges the ECU */
  CHECK(Stats(0).sent == sent && !can[0].normal && !can[1].normal);
  ecu_tx.clear(); Run(1); sender = -1;
  Down(0); Down(1); Run(2);
  printf("listen-only: no acknowledge, nothing sent\n");
}

#if TEST_CAN_TX
static void TestPcStall(void)
{
  Up(0, true); Up(1, true); Run(2); Forget();
  for (int i = 0; i < 9000; i++) { ecu_tx.push_back(Next(true, 0x140)); }
  for (int i = 0; i < 300; i++) { host[0].queue.push_back(Next(true, 0x100)); }
  Run(10); pc_reads = false; Run(700); pc_reads = true; Run(700);
#if TEST_HYPERRAM
  CheckStream(0, 300); CheckStream(1, 0);
  printf("PC stalls for 0.7 s: nothing lost, order kept\n");
#else
  /* Without HyperRAM the queue overflows. Echoes must still all come. */
  CHECK(CAN_CaptureBuffer_GetDropped() > 0U);
  CHECK(host[0].echoes == 300U && host[0].open.empty());
  CHECK(host[0].got.size() < bus_seen[0].size());
  printf("PC stalls for 0.7 s: %u records lost, but no echo\n", CAN_CaptureBuffer_GetDropped());
#endif
  Down(0); Down(1); Run(2);
}

#endif

#if TEST_HYPERRAM
/* After a fault each open channel hears once that BA2 stopped. */
static void TestStopped(void)
{
  auto stopped = [](int ch)
  {
    size_t n = 0;
    for (const Fault &f : host[ch].errors)
    {
      n += f.id == (GS_CAN_ERR_BUSOFF | GS_CAN_ERR_CNT) && f.data[0] == GS_CAN_ERR_BA2_STOPPED;
    }
    return n;
  };
  auto wait = [](int polls) { while (polls-- > 0) { GS_USB_App_StoppedPoll(); Advance(10); } };

  hUsbDeviceHS.dev_state = USBD_STATE_CONFIGURED;
  Down(0); Down(1); Run(5);
  want_times = true;
  CHECK(Up(0, true, true) == USBD_OK); Run(5); Forget();
  pc_reads = false;                     /* frames are on their way to the PC */
  for (int i = 0; i < 20; i++) { Receive(&can[0], Next(true, 0x140)); Advance(80); Loop(); }
  wait(100);
  CHECK(stopped(0) == 0U);
  pc_reads = true; wait(500);
  CHECK(stopped(0) == 1U && host[0].got.size() >= 1U && host[1].errors.empty());
  CHECK(Up(1, true, true) == USBD_OK); wait(500);     /* opened too late */
  CHECK(stopped(0) == 1U && stopped(1) == 1U);
  Down(1); wait(500); CHECK(host[1].errors.empty());
  uint32_t v;
  CHECK(Ask(0xC1, GS_USB_BREQ_GET_STATE, 0, 12) == USBD_OK && ctl_size == 12U);
  memcpy(&v, ctl_data, 4); CHECK(v == CAN_BUS_STOPPED);
  printf("stopped after a fault: every open channel hears it once\n");
}
#endif

#if BA2_CAN_PLAYBACK
#include "test_play.h"
#endif

int main(int argc, char **)
{
  verbose = argc > 1;
  for (int i = 0; i < 2; i++)
  {
    SimCan &c = can[i];
    c.h = i == 0 ? &hfdcan3 : &hfdcan1; c.h->Instance = &c.regs;
    Reg *r = &c.regs.RXF0S;
    for (int k = R_RXF0S; k <= R_TXBAR; k++) { r[k].can = &c; r[k].kind = k; }
    /* Message RAM addresses have 32 bits. */
    c.rx_ram = (uint32_t *)mmap(nullptr, 65536, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    CHECK(c.rx_ram != MAP_FAILED);
    c.event_ram = c.rx_ram + 64 * 18; c.tx_ram = c.event_ram + 12;
  }
  CAN_Sniffer_StartTime(); CAN_Sniffer_Init(); GS_USB_App_Init();
#if TEST_HYPERRAM
  CAN_Buffers_Init();
#endif
  USBD_GS_USB.Init(&hUsbDeviceHS, 0); hUsbDeviceHS.dev_state = USBD_STATE_CONFIGURED;
  Run(5); TestClock(); TestHealthRequests();
#if TEST_CAN_TX
  TestTraffic(true, 4000); TestTraffic(false, 2000);
  TestNoAcknowledge(); TestBusOff(); TestRestart(); TestManyOpen(); TestRejected();
  TestOldCounters();
  TestListenOnly(); TestPcStall(); TestTraffic(true, 500);
#if TEST_HYPERRAM
  TestSparse(); TestLoss(); TestSendingOff(); TestPlayback();
  want_times = false; TestTraffic(true, 500);   /* a program that wants no times */
#endif
  CHECK(now_us > 0x100000000ULL);
#else
  CHECK(Up(0, true) != USBD_OK); Run(5); CHECK(!can[0].busy);
  TestOldCounters();
  TestListenOnly();
  Up(0, true, true); Up(1, true, true); Run(2); Forget();
  /* The ECU gets its acknowledge from a node the simulation doesn't have. */
  for (int i = 0; i < 3000; i++)
  {
    Msg m = Next(true, 0x140); frame_start = now_us;
    for (int c = 0; c < 2; c++)
    { Receive(&can[c], m); bus_seen[c].push_back({ m, false, (uint32_t)frame_start }); }
    Advance(80); Loop();
  }
  Run(5); CheckStream(0, 0); CheckStream(1, 0);
  printf("receive-only build: refuses to send, receives as before\n");
#endif
  TestUsbDead();
#if TEST_HYPERRAM
  TestStopped();                        /* the last one: there is no way back */
#endif
  printf("can_tx: all tests passed\n");
  return 0;
}
