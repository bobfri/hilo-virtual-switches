// Types, encryption, radio, storage and sending for one repeater with virtual switches behind it.
#pragma once
#ifdef HILO_ZIGBEE_IMPL  // ESPHome includes every header in main.cpp; this is only for hilo_zigbee.cpp
#include "compat.h"
#include "esp_ieee802154.h"
#include "esp_mac.h"
#include "mbedtls/aes.h"
#include "soc/ieee802154_reg.h"
#include "soc/soc.h"

#define NDEV 25   // device 0 is the repeater (and switch 1); the rest live behind it
#define CAP(i) ((i) ? 0x8C : 0x8E)  // end device / router; mains powered, always listening
#define LE16(p) ((uint16_t)((p)[0] | ((p)[1] << 8)))
#define LE32(p) ((uint32_t)LE16(p) | ((uint32_t)LE16((p) + 2) << 16))

// ---------------------------------------------------------------- types
struct RxFrame { uint8_t len; int8_t rssi; uint8_t d[127]; };
struct Buf {
  uint8_t d[160]; int n = 0;
  void u8(uint8_t v) { if (n < 160) d[n++] = v; }
  void u16(uint16_t v) { u8(v); u8(v >> 8); }
  void u32(uint32_t v) { u16(v); u16(v >> 16); }
  void raw(const uint8_t *p, int l) { while (l-- > 0) u8(*p++); }
};
enum State : uint8_t { IDLE, WAITKEY, INTERVIEW, WAITTCLK, WAITCONFIRM, READY };
static const char *stateName[] = {"not joined", "waiting for network key", "on network", "asking for own key", "verifying key", "ready"};
struct Dev {
  uint8_t eui[8]; uint16_t sh, parent; State st;
  uint32_t nwkCtr, savedCtr, apsSecCtr; uint8_t nseq, apsCtr, zseq;
  uint8_t tclk[16]; bool on;
  uint32_t tState, tPoll, tReport, tRepMax; int tries, pollFails; uint8_t hubEp; uint32_t fastUntil;
  uint32_t rejoinAt; int quick; uint16_t keepSh; uint32_t repAt; int repN;  // coming back after "leave and rejoin"
};
struct Net {
  uint16_t pan; uint8_t ch; uint8_t epid[8]; uint8_t key[2][16]; uint8_t seq[2]; bool have[2];
  uint8_t active; uint8_t tc[8]; bool known;
};
struct SavedDev { uint16_t sh, parent; uint8_t st, on, hubEp; uint8_t tclk[16]; uint32_t rep; };
struct Saved { uint8_t ver; Net net; SavedDev d[NDEV]; };

static Dev dev[NDEV];
static bool linked[NDEV];            // only these appear in Hilo (device 0 always does)
static const char *modelName[NDEV];  // what Hilo shows as the model: the linked HA entity
static Net net;
static Preferences prefs;
static QueueHandle_t rxq;
static SemaphoreHandle_t txSem;
static volatile int txRes;
static volatile bool txPend;  // hub said it is holding a message for us
static uint8_t macSeq;
static const uint8_t DEFKEY[17] = "ZigBeeAlliance09";  // public, defined by the Zigbee standard

// ---------------------------------------------------------------- encryption
static void aesEnc(const uint8_t *k, const uint8_t *in, uint8_t *out) {
  mbedtls_aes_context c;
  mbedtls_aes_init(&c);
  mbedtls_aes_setkey_enc(&c, k, 128);
  mbedtls_aes_crypt_ecb(&c, MBEDTLS_AES_ENCRYPT, in, out);
  mbedtls_aes_free(&c);
}
static void mmo(const uint8_t *m, int len, uint8_t *h) {
  uint8_t b[96] = {0}, s[16] = {0}, o[16];
  memcpy(b, m, len);
  b[len] = 0x80;
  int t = len + 1;
  while (t % 16 != 14) t++;
  b[t] = (len * 8) >> 8;
  b[t + 1] = len * 8;
  t += 2;
  for (int i = 0; i < t; i += 16) {
    aesEnc(s, b + i, o);
    for (int j = 0; j < 16; j++) s[j] = o[j] ^ b[i + j];
  }
  memcpy(h, s, 16);
}
static void keyHash(const uint8_t *k, uint8_t t, uint8_t *out) {
  uint8_t b[33], in[16];
  for (int i = 0; i < 16; i++) b[i] = k[i] ^ 0x36;
  b[16] = t;
  mmo(b, 17, in);
  for (int i = 0; i < 16; i++) b[i] = k[i] ^ 0x5c;
  memcpy(b + 16, in, 16);
  mmo(b, 32, out);
}
// CCM*, 4-byte MIC, 13-byte nonce. Encrypt appends the MIC; decrypt returns false if it is wrong.
static bool ccm(bool enc, const uint8_t *k, const uint8_t *nonce, const uint8_t *a, int al, uint8_t *m, int ml) {
  uint8_t x[16], b[16], s[16], s0[16];
  auto ctr = [&](uint16_t i, uint8_t *o) {
    b[0] = 1; memcpy(b + 1, nonce, 13); b[14] = i >> 8; b[15] = i; aesEnc(k, b, o);
  };
  auto crypt = [&]() {
    for (int i = 0; i < ml; i++) { if (i % 16 == 0) ctr(i / 16 + 1, s); m[i] ^= s[i % 16]; }
  };
  ctr(0, s0);
  if (!enc) crypt();
  b[0] = 0x49; memcpy(b + 1, nonce, 13); b[14] = ml >> 8; b[15] = ml;
  aesEnc(k, b, x);
  int pos = 0;
  auto put = [&](uint8_t v) {
    x[pos++] ^= v;
    if (pos == 16) { uint8_t o[16]; aesEnc(k, x, o); memcpy(x, o, 16); pos = 0; }
  };
  put(al >> 8); put(al);
  for (int i = 0; i < al; i++) put(a[i]);
  while (pos) put(0);
  for (int i = 0; i < ml; i++) put(m[i]);
  while (pos) put(0);
  for (int i = 0; i < 4; i++) x[i] ^= s0[i];
  if (enc) { crypt(); memcpy(m + ml, x, 4); return true; }
  return memcmp(m + ml, x, 4) == 0;
}
static void mkNonce(uint8_t *n, const uint8_t *eui, uint32_t c, uint8_t sc) {
  memcpy(n, eui, 8);
  n[8] = c; n[9] = c >> 8; n[10] = c >> 16; n[11] = c >> 24; n[12] = sc;
}
static bool hexEq(const uint8_t *d, const char *h) {
  for (; h[0]; h += 2, d++) {
    char t[3] = {h[0], h[1], 0};
    if (strtol(t, 0, 16) != *d) return false;
  }
  return true;
}
// Reference values were computed separately on a PC with another library.
static bool selfTest() {
  uint8_t h[16], c0 = 0xC0, k[16], n[13], a[23], m[41];
  bool ok = true;
  mmo(&c0, 1, h); ok &= hexEq(h, "ae3a102a28d43ee0d4a09e22788b206c");
  keyHash(DEFKEY, 0, h); ok &= hexEq(h, "4bab0f173e1434a2d572e1c1ef478782");
  keyHash(DEFKEY, 2, h); ok &= hexEq(h, "c5a47035c332ccbf251571d8baded188");
  keyHash(DEFKEY, 3, h); ok &= hexEq(h, "1ab128df1639a1246aaba72a6a559124");
  for (int i = 0; i < 16; i++) k[i] = 0xC0 + i;
  for (int i = 0; i < 13; i++) n[i] = i;
  for (int i = 0; i < 23; i++) a[i] = i;
  for (int i = 0; i < 37; i++) m[i] = 0x40 + i;
  ccm(true, k, n, a, 23, m, 37);
  ok &= hexEq(m, "8442590e2d6f20ace0d2fbe23b023f42d53fc250f2b5974fcd81f78018631c82095f7b1ed9928dd243");
  ok &= ccm(false, k, n, a, 23, m, 37) && m[0] == 0x40 && m[36] == 0x64;
  ccm(true, k, n, a, 23, m, 37);
  m[0] ^= 1;
  ok &= !ccm(false, k, n, a, 23, m, 37);  // a changed message must be rejected
  return ok;
}

// ---------------------------------------------------------------- radio
extern "C" void IRAM_ATTR esp_ieee802154_receive_done(uint8_t *f, esp_ieee802154_frame_info_t *info) {
  static RxFrame r;
  BaseType_t w = pdFALSE;
  if (f[0] >= 5 && f[0] <= 127) {
    r.len = f[0] - 2;
    r.rssi = info->rssi;
    for (int i = 0; i < r.len; i++) r.d[i] = f[i + 1];
    xQueueSendFromISR(rxq, &r, &w);
  }
  esp_ieee802154_receive_handle_done(f);
  if (w) portYIELD_FROM_ISR();
}
extern "C" void IRAM_ATTR esp_ieee802154_transmit_done(const uint8_t *f, const uint8_t *ack, esp_ieee802154_frame_info_t *info) {
  BaseType_t w = pdFALSE;
  txPend = ack && (ack[1] & 0x10);
  if (ack) esp_ieee802154_receive_handle_done(ack);
  txRes = 1;
  xSemaphoreGiveFromISR(txSem, &w);
  if (w) portYIELD_FROM_ISR();
}
extern "C" void IRAM_ATTR esp_ieee802154_transmit_failed(const uint8_t *f, esp_ieee802154_tx_error_t e) {
  BaseType_t w = pdFALSE;
  txRes = -(int)e;
  xSemaphoreGiveFromISR(txSem, &w);
  if (w) portYIELD_FROM_ISR();
}

// The C6 has 4 hardware address slots; the prebuilt driver only uses slot 0.
#define SLOT(n, off) (IEEE802154_INF0_SHORT_ADDR_REG + (n) * 0x10 + (off))
static void setSlot(int i) {
  Dev &d = dev[i];
  if (i) return;  // only the repeater is on the air; the others have no radio address
  int n = 0;
  REG_WRITE(SLOT(n, 0), d.sh);
  REG_WRITE(SLOT(n, 4), net.known ? net.pan : 0xFFFF);
  REG_WRITE(SLOT(n, 8), LE32(d.eui));
  REG_WRITE(SLOT(n, 12), LE32(d.eui + 4));
}
static void applySlots() {
  setSlot(0);
  REG_SET_BIT(IEEE802154_CTRL_CFG_REG, IEEE802154_MAC_INF0_ENABLE);
}
// Radio quality, printed and reset regularly
static uint32_t txOk, txFail, txErr[8], rxHub;
static int32_t rssiSum;
static int rssiMin, rssiMax;
static bool radioTx(const uint8_t *p, int n) {
  static uint8_t f[128];
  if (n > 125) { Serial.println("! frame too long"); return false; }
  f[0] = n + 2;
  memcpy(f + 1, p, n);
  int tries = 0;
  uint32_t t0 = millis();
  // Wi-Fi taking the radio is not a real attempt: wait for it, up to 250 ms.
  while (tries < 6 && millis() - t0 < 250) {
    delayMicroseconds(320 * (esp_random() % (1 << min(3 + tries, 5))));
    xSemaphoreTake(txSem, 0);
    if (esp_ieee802154_transmit(f, true) != ESP_OK) { delay(2); continue; }
    if (!xSemaphoreTake(txSem, pdMS_TO_TICKS(40))) { txErr[7]++; tries++; continue; }
    if (txRes == 1) { txOk++; return true; }
    txErr[-txRes & 7]++;
    if (txRes == -(int)ESP_IEEE802154_TX_ERR_COEXIST) delay(2 + esp_random() % 6);
    else tries++;
  }
  txFail++;
  return false;
}
static void radioStats() {
  Serial.printf("Radio: %lu sent, %lu failed; retries: busy %lu, no reply %lu, Wi-Fi %lu, other %lu; from hub: %lu, signal %d (%d to %d)\n",
                (unsigned long)txOk, (unsigned long)txFail, (unsigned long)txErr[1], (unsigned long)(txErr[3] + txErr[4]), (unsigned long)txErr[5],
                (unsigned long)(txErr[0] + txErr[2] + txErr[6] + txErr[7]), (unsigned long)rxHub, rxHub ? (int)(rssiSum / (int)rxHub) : 0, rssiMin, rssiMax);
  txOk = txFail = rxHub = 0;
  rssiSum = 0;
  memset(txErr, 0, sizeof txErr);
}

// ---------------------------------------------------------------- storage
static void save() {
  static Saved s;
  memset(&s, 0, sizeof s);
  s.ver = 1;
  s.net = net;
  for (int i = 0; i < NDEV; i++) {
    s.d[i].sh = dev[i].sh; s.d[i].parent = dev[i].parent; s.d[i].st = dev[i].st;
    s.d[i].on = dev[i].on; s.d[i].hubEp = dev[i].hubEp; s.d[i].rep = dev[i].tRepMax;
    memcpy(s.d[i].tclk, dev[i].tclk, 16);
  }
  prefs.putBytes("state", &s, sizeof s);
}
static void ctrName(int i, char *k) { k[0] = 'c'; k[1] = '0' + i; k[2] = 0; }
// Frame counters must never be reused, even after a power cut or a reset.
static uint32_t nextCtr(int i) {
  Dev &d = dev[i];
  if (d.nwkCtr >= d.savedCtr) {
    char k[3]; ctrName(i, k);
    d.savedCtr = d.nwkCtr + 1000;
    prefs.putUInt(k, d.savedCtr);
  }
  return d.nwkCtr++;
}
static void clearDev(int i) {
  Dev &d = dev[i];
  d.sh = 0xFFFF; d.parent = 0; d.st = IDLE; d.tries = d.pollFails = 0; d.rejoinAt = 0; d.hubEp = 1; d.tRepMax = 300000;
  memcpy(d.tclk, DEFKEY, 16);
}
static void load() {
  for (int i = 0; i < NDEV; i++) {
    char k[3]; ctrName(i, k);
    clearDev(i);
    dev[i].nwkCtr = dev[i].savedCtr = prefs.getUInt(k, 0);
    dev[i].apsCtr = esp_random();
    dev[i].nseq = esp_random();
  }
  memset(&net, 0, sizeof net);
  static Saved s;
  memset(&s, 0, sizeof s);  // a file from fewer devices is fine: the rest start unpaired
  size_t len = prefs.getBytesLength("state");
  if (len < offsetof(Saved, d) + sizeof(SavedDev) || len > sizeof s) return;
  prefs.getBytes("state", &s, len);
  if (s.ver != 1) return;
  bool any = false;
  for (int i = 0; i < NDEV; i++) {
    dev[i].on = s.d[i].on;
    if (s.d[i].st < INTERVIEW) continue;
    dev[i].sh = s.d[i].sh; dev[i].parent = s.d[i].parent; dev[i].hubEp = s.d[i].hubEp; dev[i].tRepMax = s.d[i].rep;
    memcpy(dev[i].tclk, s.d[i].tclk, 16);
    dev[i].st = READY;
    dev[i].keepSh = dev[i].sh;
    any = true;
  }
  if (any) net = s.net;
}
static void forgetAll() {
  Serial.println("Forgetting the network and restarting...");
  prefs.remove("state");
  delay(200);
  ESP.restart();
}

// ---------------------------------------------------------------- sending
static bool sendNwk(int i, uint16_t dst, bool cmd, const Buf &pl, bool withIeee = false, uint8_t radius = 30) {
  Dev &d = dev[i];
  Buf b;
  uint16_t fc = 0x0208 | (cmd ? 1 : 0) | (withIeee ? 0x1000 : 0);
  if (!cmd && dst < 0xFFF8) fc |= 0x40;  // allow route discovery
  b.u16(fc); b.u16(dst); b.u16(d.sh); b.u8(radius); b.u8(d.nseq++);
  if (withIeee) b.raw(d.eui, 8);
  int sc = b.n;
  uint32_t c = nextCtr(0);  // every hop is secured by the repeater, which is what transmits
  b.u8(0x2D); b.u32(c); b.raw(dev[0].eui, 8); b.u8(net.seq[net.active]);
  int a = b.n;
  b.raw(pl.d, pl.n);
  if (b.n > 112) { Serial.println("! packet too long"); return false; }
  uint8_t n[13];
  mkNonce(n, dev[0].eui, c, 0x2D);
  ccm(true, net.key[net.active], n, b.d, a, b.d + a, pl.n);
  b.n += 4;
  b.d[sc] = 0x28;
  bool bc = dst >= 0xFFF8;
  Buf m;
  m.u16(bc ? 0x8841 : 0x8861); m.u8(macSeq++); m.u16(net.pan); m.u16(bc ? 0xFFFF : dev[0].parent); m.u16(dev[0].sh); m.raw(b.d, b.n);
  bool ok = radioTx(m.d, m.n);
  if (!ok) Serial.printf("[%d] send failed (result %d)\n", i + 1, txRes);
  return ok;
}
static bool sendAps(int i, uint16_t dst, uint8_t dep, uint8_t sep, uint16_t cl, uint16_t prof, const Buf &pl) {
  Buf b;
  b.u8(dst >= 0xFFF8 ? 0x08 : 0x00); b.u8(dep); b.u16(cl); b.u16(prof); b.u8(sep); b.u8(dev[i].apsCtr++);
  b.raw(pl.d, pl.n);
  return sendNwk(i, dst, false, b);
}
static bool sendApsCmd(int i, const Buf &pl, bool enc) {
  Dev &d = dev[i];
  Buf b;
  b.u8(enc ? 0x21 : 0x01); b.u8(d.apsCtr++);
  if (enc) {
    int sc = b.n;
    uint32_t c = nextCtr(i);  // shares the saved counter, so it never repeats either
    b.u8(0x25); b.u32(c); b.raw(d.eui, 8);
    int a = b.n;
    b.raw(pl.d, pl.n);
    uint8_t n[13];
    mkNonce(n, d.eui, c, 0x25);
    ccm(true, d.tclk, n, b.d, a, b.d + a, pl.n);
    b.n += 4;
    b.d[sc] = 0x20;
  } else {
    b.raw(pl.d, pl.n);
  }
  return sendNwk(i, 0x0000, false, b, true);
}
static void macPoll(int i, bool ext) {
  Dev &d = dev[i];
  Buf b;
  b.u16(ext ? 0xC863 : 0x8863); b.u8(macSeq++); b.u16(net.pan); b.u16(d.parent);
  if (ext) b.raw(d.eui, 8); else b.u16(d.sh);
  b.u8(4);
  bool ok = radioTx(b.d, b.n);
  if (ext) return;
  d.pollFails = ok ? 0 : d.pollFails + 1;
  if (d.pollFails == 5) Serial.printf("[%d] parent is not answering\n", i + 1);
}
static void announce(int i) {
  Buf b;
  b.u8(dev[i].zseq++); b.u16(dev[i].sh); b.raw(dev[i].eui, 8); b.u8(CAP(i));
  sendAps(i, 0xFFFD, 0, 0, 0x0013, 0, b);
}
// Tell the hub which way to send messages for this device.
static void routeRecord(int i) {
  Buf b;
  b.u8(0x05);
  if (i) { b.u8(1); b.u16(dev[0].sh); } else b.u8(0);
  sendNwk(i, 0x0000, true, b, true);
}
static uint8_t hubCost = 0;  // how well the hub hears us, from its own link status
static int8_t hubRssi = -70;
static void linkStatus() {
  Buf b;
  b.u8(0x08); b.u8(0x61); b.u16(dev[0].parent); b.u8((hubRssi > -80 ? 1 : 3) | (hubCost << 4));
  sendNwk(0, 0xFFFC, true, b, true, 1);
}
static void routeReply(uint8_t id, uint16_t origin, uint16_t target) {
  Buf b;
  b.u8(0x02); b.u8(0); b.u8(id); b.u16(origin); b.u16(target); b.u8(0);
  sendNwk(0, dev[0].parent, true, b);
}
// "A new device has joined behind me": the hub answers with its network key.
static void updateDevice(int i, bool enc, uint8_t status = 1) {  // 1 = new, 0 = back with its key
  Buf b;
  b.u8(0x06); b.raw(dev[i].eui, 8); b.u16(dev[i].sh); b.u8(status);
  sendApsCmd(0, b, enc);
}
static void reportOnOff(int i) {
  Dev &d = dev[i];
  if (d.st < INTERVIEW) return;
  Buf b;
  b.u8(0x18); b.u8(d.zseq++); b.u8(0x0A); b.u16(0); b.u8(0x10); b.u8(d.on);
  sendAps(i, 0x0000, d.hubEp, 1, 0x0006, 0x0104, b);
  d.tReport = millis();
}
// Hilo shows a switch as offline until it reports its state, so do that a few times.
static void reportSoon(int i, uint32_t wait) { dev[i].repAt = (millis() + wait) | 1; dev[i].repN = 3; }
static void setOn(int i, bool on) {
  bool changed = dev[i].on != on;
  dev[i].on = on;
  Serial.printf(">>> Switch %d is now %s\n", i + 1, on ? "ON" : "OFF");
  if (changed) { reportOnOff(i); save(); }
}
#endif  // HILO_ZIGBEE_IMPL
