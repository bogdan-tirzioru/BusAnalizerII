/* Playback (can_play.c), included by test_can_tx.cpp. The PC here does what
 * python/ba2/playback.py does. */
struct PlayFrame { uint64_t time; int ch; Msg msg; };
static uint32_t play_id = 0x70000;
static std::vector<PlayFrame> play_file;
static size_t play_sent;
static bool play_refill = true;

static CAN_PlayStatus PlayStatus(void)
{
  CAN_PlayStatus s;
  in_irq = true;
  CHECK(Ask(0xC0, GS_USB_BA2_PLAY_STATUS, 0, 512) == USBD_OK && ctl_size == sizeof(s));
  in_irq = false;
  memcpy(&s, ctl_data, sizeof(s)); CHECK(s.magic == CAN_PLAY_MAGIC && s.size == sizeof(s));
  return s;
}
static bool PlayPrepare(uint32_t channels, uint32_t late = 0)
{
  CAN_PlayConfig c = { ++play_id, (uint32_t)play_file.size(), channels, late };
  play_sent = 0; play_queue.clear();
  in_irq = true;
  CHECK(Ask(0x40, GS_USB_BA2_PLAY_PREPARE, 0, sizeof(c)) == USBD_OK && ep0_buffer != nullptr);
  memcpy(ep0_buffer, &c, sizeof(c));
  bool ok = USBD_GS_USB.EP0_RxReady(&hUsbDeviceHS) == USBD_OK;
  in_irq = false;
  for (int i = 0; ok && i < 2000 && PlayStatus().id != play_id; i++) { Loop(); }
  return ok && PlayStatus().id == play_id;
}
static std::vector<uint8_t> PlayPacket(size_t first)
{
  CAN_PlayPacket p;
  memset(&p, 0, sizeof(p));
  p.magic = CAN_PLAY_MAGIC; p.id = play_id; p.first = (uint32_t)first;
  for (size_t i = 0; i < 6 && first + i < play_file.size(); i++)
  {
    const PlayFrame &f = play_file[first + i];
    p.records[i].time_us = f.time; p.records[i].frame.id = f.msg.id;
    p.records[i].frame.dlc = f.msg.dlc;
    p.records[i].frame.flags = f.msg.flags | (f.ch == 0 ? CAN_FRAME_FLAG_CHANNEL_2 : 0);
    memcpy(p.records[i].frame.data, f.msg.data, 64);
  }
  uint32_t w[124];
  static_assert(sizeof(p) == 512U, "");
  memcpy(w, (uint8_t *)&p + 16, sizeof(w));
  for (uint32_t i = 0; i < 124; i++) { p.sum = ((p.sum << 1) | (p.sum >> 31)) + w[i]; }
  return std::vector<uint8_t>((uint8_t *)&p, (uint8_t *)&p + sizeof(p));
}
static CAN_PlayStatus PlayFeed(void)
{
  CAN_PlayStatus s = PlayStatus();
  while (play_refill && play_sent < s.limit && play_queue.size() < 32U &&
         (s.state >= CAN_PLAY_LOADING && s.state <= CAN_PLAY_PLAYING))
  { play_queue.push_back(PlayPacket(play_sent)); play_sent += 6U; }
  return s;
}
static void PlayPrint(const CAN_PlayStatus &s);
static CAN_PlayStatus PlayUntil(uint32_t state, uint32_t ms)
{
  uint64_t end = now_us + ms * 1000ULL;
  CAN_PlayStatus s = PlayFeed();
  while (s.state != state && now_us < end) { Loop(); s = PlayFeed(); }
  if (s.state != state)
  { PlayPrint(s); }
  CHECK(s.state == state);
  return s;
}
static void PlayPrint(const CAN_PlayStatus &s)
{
  printf("  state %u, reason %u, channel %u, detail %u, accepted %u, sent %u + %u of %u, late %d and %d us, least %u\n",
         s.state, s.reason, s.channel, s.detail, s.accepted, s.channels[0].sent, s.channels[1].sent, s.total,
         s.channels[0].max_us, s.channels[1].max_us, s.least);
}
static bool PlayStart(void)
{
  in_irq = true;
  bool ok = Ask(0x40, GS_USB_BA2_PLAY_START, (uint16_t)play_id, 0) == USBD_OK && PlayStatus().state == CAN_PLAY_PLAYING;
  in_irq = false; return ok;
}
static void PlayStop(void) { CHECK(Ask(0x40, GS_USB_BA2_PLAY_STOP, 0, 0) == USBD_OK); }

/* Each frame once and in order. Returns the largest distance from its time. */
static uint64_t PlayCompare(uint64_t start, size_t n[2])
{
  uint64_t worst = 0;
  size_t i[2] = {};
  for (const PlayFrame &f : play_file)
  {
    if (i[f.ch] >= n[f.ch]) { continue; }
    CHECK(i[f.ch] < played[f.ch].size());
    const Expected &e = played[f.ch][i[f.ch]++];
    CHECK(e.msg == f.msg);
    CHECK(e.start >= start + f.time);
    worst = std::max(worst, e.start - (start + f.time));
  }
  CHECK(played[0].size() == n[0] && played[1].size() == n[1]);
  return worst;
}
static void PlayMake(size_t count, uint32_t gap_min, uint32_t gap_max, bool fd = true, int only = -1)
{
  uint64_t t = 0;
  play_file.clear();
  for (size_t i = 0; i < count; i++)
  {
    int ch = only >= 0 ? only : rand() % 2;
    play_file.push_back({ t, ch, Next(fd, ch ? 0x300 : 0x200) });
    t += gap_min + (uint32_t)rand() % (gap_max - gap_min + 1U);
  }
}
static void PlayCounts(size_t n[2])
{ n[0] = n[1] = 0; for (const PlayFrame &f : play_file) { n[f.ch]++; } }

/* Nothing else on the bus: every frame starts at its microsecond. */
static void TestPlayExact(void)
{
  size_t n[2];
  Up(0, true); Up(1, true); Run(2); Forget();
  PlayMake(6000, 160, 600); play_file[3000].time += 0;
  for (size_t i = 3000; i < play_file.size(); i++) { play_file[i].time += 400000U; }  /* a long pause */
  PlayCounts(n);
  CHECK(PlayPrepare(3)); PlayUntil(CAN_PLAY_READY, 500);
  Run(5); CHECK(bus_log.empty());
  uint64_t before = now_us;
  CHECK(PlayStart());
  CAN_PlayStatus s = PlayUntil(CAN_PLAY_ENDED, 4000);
  uint64_t start = s.start_us - (uint64_t)65536U * 0U;
  start = before + (uint32_t)((uint32_t)s.start_us - clock_offset - (uint32_t)before);
  CHECK(start - before <= 40U);
  CHECK(s.reason == CAN_PLAY_DONE);
  uint64_t worst = PlayCompare(start, n);
  printf("  start after %llu us, worst frame %llu us late, BA2 says %d and %d, request %u and %u us\n",
         (unsigned long long)(start - before), (unsigned long long)worst, s.channels[0].max_us,
         s.channels[1].max_us, s.channels[0].release_max_us, s.channels[1].release_max_us);
  CHECK(worst <= 3U);
  CHECK((uint64_t)std::max(s.channels[0].max_us, s.channels[1].max_us) == worst);
  CHECK(s.channels[0].min_us >= 0 && s.channels[0].over_10us == 0U);
  CHECK(s.channels[0].sent == n[0] && s.channels[1].sent == n[1]);
  CheckStream(0, 0); CheckStream(1, 0);     /* the PC sees them as received */
  CHECK(sim_priority[TIM3_IRQn] == 0U);    /* nothing in BA2 delays it */
  Down(0); Down(1); Run(2);
  printf("playback: 6000 frames at their microsecond, also after a pause\n");
}

/* More than the RAM holds, at full bus load, while the PC sends as well. */
static void TestPlayLong(void)
{
  size_t n[2];
  Up(0, true); Up(1, true); Run(2); Forget();
  PlayMake(70000, 60, 200); PlayCounts(n);
  CHECK(PlayPrepare(3, 2000000)); PlayUntil(CAN_PLAY_READY, 4000);
  CHECK(PlayStatus().accepted < 60000U);
  CHECK(PlayStart());
  for (int i = 0; i < 3000; i++)
  { host[0].queue.push_back(Next(true, 0x100)); host[1].queue.push_back(Next(true, 0x180)); }
  for (int i = 0; i < 1000; i++) { ecu_tx.push_back(Next(true, 0x140)); }
  CAN_PlayStatus s = PlayUntil(CAN_PLAY_ENDED, 20000);
  PlayPrint(s);
  CHECK(s.reason == CAN_PLAY_DONE && s.least > 0U && s.least < 52000U);
  Run(100);
  PlayCompare(0, n);
  CheckStream(0, 3000); CheckStream(1, 3000);
  Down(0); Down(1); Run(2);
  printf("playback: 70000 frames, refilled, with frames of the PC and an ECU between them; "
         "at least %u in the RAM\n", s.least);
}

static void PlayGood(uint32_t channels)
{
  size_t n[2]; PlayCounts(n); Run(20); Forget();
  for (Host &h : host) { h.got.clear(); h.echoes = 0; }
  CHECK(PlayPrepare(channels)); PlayUntil(CAN_PLAY_READY, 500); CHECK(PlayStart());
  CAN_PlayStatus s = PlayUntil(CAN_PLAY_ENDED, 2000);
  CHECK(s.reason == CAN_PLAY_DONE); PlayCompare(0, n); Run(2);
  CheckStream(0, 0); CheckStream(1, 0);
}

static void TestPlayEnds(void)
{
  CAN_PlayStatus s;
  size_t n[2];
  uint32_t logged = 0;
  auto log = [&]() { uint32_t k = 0; for (int p = 0; p < PARTS; p++) { k += faults[p][FAULT_PLAYBACK]; } return k; };
  logged = log();

  Up(0, true); Up(1, true); Run(2);
  PlayMake(3000, 100, 300);
  CHECK(!PlayStart());                       /* nothing loaded */
  /* A command stops it; it can be loaded again at once. */
  Forget(); CHECK(PlayPrepare(3)); CHECK(!PlayStart());
  PlayUntil(CAN_PLAY_READY, 500); CHECK(PlayStart()); CHECK(!PlayStart());
  { CAN_PlayConfig c = { 5, 100, 3, 0 }; in_irq = true;
    CHECK(Ask(0x40, GS_USB_BA2_PLAY_PREPARE, 0, 16) == USBD_OK); memcpy(ep0_buffer, &c, 16);
    CHECK(USBD_GS_USB.EP0_RxReady(&hUsbDeviceHS) != USBD_OK); in_irq = false; }
  Run(50); PlayStop(); s = PlayUntil(CAN_PLAY_ENDED, 10);
  CHECK(s.reason == CAN_PLAY_COMMAND && log() == logged);
  n[0] = s.channels[0].sent; n[1] = s.channels[1].sent; Run(50);
  CHECK(n[0] > 20U && n[0] + n[1] < 1000U); PlayCompare(0, n); CheckStream(0, 0);
  PlayGood(3);

  /* Nobody acknowledges. The frames in the controller are not sent later. */
  Down(1); Run(2); PlayMake(300, 100, 300, true, 0); ecu_on = false; Forget();
  CHECK(PlayPrepare(1)); PlayUntil(CAN_PLAY_READY, 500); CHECK(PlayStart());
  s = PlayUntil(CAN_PLAY_ENDED, 400);
  CHECK(s.reason == CAN_PLAY_NOT_SENT && s.channel == 0U && log() == ++logged);
  ecu_on = true; Run(200); CHECK(bus_log.empty());
  host[0].queue.push_back(Next(true, 0x100)); Run(10); CHECK(bus_log.size() == 1U);
  PlayGood(1);

  /* The bus has no room. */
  Up(1, true); Run(2); PlayMake(4000, 20, 40); Forget();
  CHECK(PlayPrepare(3, 5000)); PlayUntil(CAN_PLAY_READY, 500); CHECK(PlayStart());
  s = PlayUntil(CAN_PLAY_ENDED, 1000); CHECK(s.reason == CAN_PLAY_LATE && log() == ++logged);

  /* Bus-off: the rest is not sent after it, frames of the PC are. */
  PlayMake(3000, 100, 300, true, 0); Forget();
  CHECK(PlayPrepare(1)); PlayUntil(CAN_PLAY_READY, 500); CHECK(PlayStart()); Run(20);
  fail_frames = 32U; s = PlayUntil(CAN_PLAY_ENDED, 400);
  CHECK(s.reason == CAN_PLAY_BUS_OFF && s.channel == 0U && log() == ++logged);
  Run(200); n[0] = bus_log.size();
  host[0].queue.push_back(Next(true, 0x100)); Run(10); CHECK(bus_log.size() == n[0] + 1U);
  PlayGood(1);

  /* The channel is closed, or not open at the start. */
  CHECK(PlayPrepare(3)); PlayUntil(CAN_PLAY_READY, 500); CHECK(PlayStart()); Run(20);
  Down(0); s = PlayUntil(CAN_PLAY_ENDED, 20);
  CHECK(s.reason == CAN_PLAY_CLOSED && s.channel == 0U && log() == ++logged);
  CHECK(PlayPrepare(1)); PlayUntil(CAN_PLAY_READY, 500); CHECK(!PlayStart());
  Up(0, true); Run(2); CHECK(PlayStart()); PlayUntil(CAN_PLAY_ENDED, 2000);

  /* The PC does not refill it. */
  PlayMake(60000, 60, 90, true, 1); CHECK(PlayPrepare(2, 2000000)); PlayUntil(CAN_PLAY_READY, 4000);
  play_refill = false; play_queue.clear(); CHECK(PlayStart());
  s = PlayUntil(CAN_PLAY_ENDED, 12000); play_refill = true;
  CHECK(s.reason == CAN_PLAY_UNDERRUN && s.least == 0U && log() == ++logged);
  CHECK(s.channels[1].sent == s.accepted / 48U * 48U);

  /* Damaged and missing packets, frames that the channel can't send. */
  PlayMake(500, 100, 300);
  CHECK(PlayPrepare(3)); play_queue.push_back(PlayPacket(0)); play_queue.back()[100] ^= 4U; Run(3);
  s = PlayStatus(); CHECK(s.state == CAN_PLAY_ENDED && s.reason == CAN_PLAY_BAD_PACKET && s.detail == 0U);
  CHECK(PlayPrepare(3)); play_queue.push_back(PlayPacket(0)); play_queue.push_back(PlayPacket(0));
  play_queue.push_back(PlayPacket(12)); Run(3);
  s = PlayStatus(); CHECK(s.state == CAN_PLAY_ENDED && s.reason == CAN_PLAY_BAD_PACKET && s.detail == 6U);
  play_file[77].msg.dlc = 16; CHECK(PlayPrepare(3)); s = PlayUntil(CAN_PLAY_ENDED, 100);
  CHECK(s.reason == CAN_PLAY_BAD_FRAME && s.detail == 77U);
  PlayMake(500, 100, 300); CHECK(PlayPrepare(1)); s = PlayUntil(CAN_PLAY_ENDED, 100);
  CHECK(s.reason == CAN_PLAY_BAD_FRAME);                  /* J5 is not part of it */
  Down(0); Run(2); Up(0, false); Run(2);                  /* FD on a classic channel */
  CHECK(PlayPrepare(3)); PlayUntil(CAN_PLAY_READY, 500); CHECK(PlayStart());
  s = PlayUntil(CAN_PLAY_ENDED, 100); CHECK(s.reason == CAN_PLAY_BAD_FRAME && s.channel == 0U);
  Down(0); Run(2); Up(0, true); Run(2);

  /* A block is damaged in the HyperRAM: once is a fault of the copy, twice ends it. */
  logged = log(); hyperram_errors = true;
  PlayMake(3000, 100, 300); CHECK(PlayPrepare(3)); PlayUntil(CAN_PLAY_READY, 500);
  hyperram[4096U + 2U * 87808U * 72U + 20U * 3840U + 99U] ^= 1U; CHECK(PlayStart());
  s = PlayUntil(CAN_PLAY_ENDED, 1000); hyperram_errors = false;
  CHECK(s.reason == CAN_PLAY_DAMAGED && s.detail == 960U && log() == ++logged);

  sending_allowed = false; CHECK(PlayPrepare(3)); PlayUntil(CAN_PLAY_READY, 500); CHECK(!PlayStart());
  sending_allowed = true; CHECK(PlayStart()); Run(10); sending_allowed = false;
  s = PlayUntil(CAN_PLAY_ENDED, 100); CHECK(s.reason == CAN_PLAY_TOO_HOT); sending_allowed = true;

  CAN_Buffers_SdStart(); Run(2); CHECK(PlayStatus().state == CAN_PLAY_IDLE);
  CHECK(PlayPrepare(3)); CHECK(PlayStatus().reason == CAN_PLAY_SD_LOG); CAN_Buffers_SdStop();
  PlayGood(3);
  Down(0); Down(1); Run(2);
  printf("playback: each early end has its reason, and the next one works\n");
}

static void TestPlayback(void)
{
  TestPlayExact(); TestPlayLong(); TestPlayEnds();
}
