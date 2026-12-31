// Receiving, answering the hub, and joining: one repeater with virtual switches behind it.
#pragma once
#ifdef HILO_ZIGBEE_IMPL  // ESPHome includes every header in main.cpp; this is only for hilo_zigbee.cpp
#include "zb3_core.h"

static uint32_t lastJoin;
static uint32_t joinUntil = 0;      // 0 = not joining
static void dropDev(int i, const char *why) {
  Serial.printf("[%d] %s\n", i + 1, why);
  if (dev[i].st == READY) {  // remember why a working switch was lost, for the log after a restart
    char t[80];
    snprintf(t, sizeof t, "switch %d, %lu min after start: %s", i + 1, (unsigned long)(millis() / 60000), why);
    prefs.putBytes("why", t, strlen(t) + 1);
  }
  clearDev(i);
  setSlot(i);
  dev[i].tState = millis() + 30000;
  if (i == 0) for (int k = 1; k < NDEV; k++) { clearDev(k); dev[k].tState = millis() + 30000; }
  bool any = false;
  for (int k = 0; k < NDEV; k++) any |= dev[k].st != IDLE;
  if (!any) memset(&net, 0, sizeof net);
  save();
}

// ---------------------------------------------------------------- ZDO: "what are you?"
static void onZdo(int i, uint16_t src, uint16_t cl, const uint8_t *p, int n, bool bc) {
  Dev &d = dev[i];
  if ((cl & 0x8000) || cl == 0x0013 || cl == 0x001F || n < 1) return;
  Buf b;
  b.u8(p[0]);
  uint16_t who = n >= 3 ? LE16(p + 1) : 0;
  bool me = n >= 3 && who == d.sh, leave = false;
  switch (cl) {
    case 0x0000:  // network address
      if (n < 9 || memcmp(p + 1, d.eui, 8)) return;
      b.u8(0); b.raw(d.eui, 8); b.u16(d.sh); break;
    case 0x0001:  // IEEE address
      if (!me) return;
      b.u8(0); b.raw(d.eui, 8); b.u16(d.sh); break;
    case 0x0002:  // node descriptor
      if (!me) return;
      b.u8(0); b.u16(d.sh); b.u8(i ? 2 : 1); b.u8(0x40); b.u8(CAP(i)); b.u16(0x131B); b.u8(82); b.u16(82); b.u16(22 << 9); b.u16(82); b.u8(0); break;
    case 0x0003:  // power descriptor
      if (!me) return;
      b.u8(0); b.u16(d.sh); b.u16(0xC110); break;
    case 0x0004:  // simple descriptor
      if (!me || n < 4) return;
      if (p[3] != 1) { b.u8(0x83); b.u16(d.sh); b.u8(0); break; }
      b.u8(0); b.u16(d.sh); b.u8(18); b.u8(1); b.u16(0x0104); b.u16(0x0009); b.u8(0);
      b.u8(5); b.u16(0); b.u16(3); b.u16(4); b.u16(5); b.u16(6); b.u8(0); break;
    case 0x0005:  // active endpoints
      if (!me) return;
      b.u8(0); b.u16(d.sh); b.u8(1); b.u8(1); break;
    case 0x0006: {  // match descriptor
      if (n < 6 || (!me && who < 0xFFF8)) return;
      bool m = false;
      if (LE16(p + 3) == 0x0104)
        for (int k = 0; k < p[5] && 7 + 2 * k < n; k++) { uint16_t q = LE16(p + 6 + 2 * k); m |= q == 0 || (q >= 3 && q <= 6); }
      if (!m && !me) return;
      b.u8(0); b.u16(d.sh); b.u8(m); if (m) b.u8(1);
      break;
    }
    case 0x0021:  // bind
      if (n >= 22 && LE16(p + 10) == 6 && p[12] == 3) d.hubEp = p[21];
      b.u8(0); break;
    case 0x0022: b.u8(0); break;                 // unbind
    case 0x0036: if (bc) { Serial.printf("[%d] hub: allow joining for %d s\n", i + 1, n > 1 ? p[1] : 0); return; } b.u8(0); break;
    case 0x0034: b.u8(0); leave = true; break;   // leave
    default: if (bc) return; b.u8(0x84); break;                  // not supported
  }
  Serial.printf("[%d] %6lu hub asked ZDO 0x%04x:", i + 1, (unsigned long)millis(), cl);
  for (int k = 1; k < n; k++) Serial.printf(" %02x", p[k]);
  Serial.println();
  sendAps(i, src, 0, 0, cl | 0x8000, 0, b);
  if (leave && i && n >= 10 && (p[9] & 0x80) && d.quick < 3) {
    d.quick++;
    d.rejoinAt = (millis() + 1000) | 1;
    Serial.printf("[%d] hub said leave and rejoin, coming back (%d)\n", i + 1, d.quick);
  } else if (leave) dropDev(i, "hub removed this device");
}

// ---------------------------------------------------------------- ZCL: attributes and on/off
struct HubCmd { uint8_t i; bool on; };
static QueueHandle_t hubq;  // commands from Hilo, on their way to Home Assistant
static void hubSet(int i, bool on) {
  bool changed = dev[i].on != on;
  dev[i].on = on;
  // Pass it on before the slow radio report, so the light reacts sooner and the
  // sync in loop() does not take the change for a mismatch.
  HubCmd c = {(uint8_t) i, on};
  xQueueSend(hubq, &c, 0);
  Serial.printf(">>> Switch %d is now %s\n", i + 1, on ? "ON" : "OFF");
  if (changed) { reportOnOff(i); save(); }
}
static bool attr(int i, uint16_t cl, uint16_t id, Buf &b) {
  auto str = [&](const char *s) { b.u8(0x42); b.u8(strlen(s)); b.raw((const uint8_t *)s, strlen(s)); };
  auto val = [&](uint8_t type, uint8_t v) { b.u8(type); b.u8(v); };
  if (id == 0xFFFD) { b.u8(0x21); b.u16(1); return true; }
  if (cl == 0) switch (id) {
    case 0: val(0x20, 8); return true;
    case 1: val(0x20, i + 1); return true;  // application version = switch number
    case 2: val(0x20, 3); return true;      // stack version: Zigbee 3
    case 3: val(0x20, 1); return true;
    case 4: str("DIY"); return true;
    case 5: case 6: {
      char t[33];
      if (id == 6) snprintf(t, 17, "Switch %d", i + 1);                       // date code, 16 characters at most
      else if (modelName[i]) snprintf(t, sizeof t, "%s", modelName[i]);       // model, 32 at most
      else snprintf(t, sizeof t, "Not linked %d", i + 1);
      str(t);
      return true;
    }
    case 7: val(0x30, 1); return true;
    case 0x4000: str("0.1"); return true;
  }
  if (cl == 3 && id == 0) { b.u8(0x21); b.u16(0); return true; }
  if (cl == 4 && id == 0) { val(0x18, 0); return true; }
  if (cl == 6 && id == 0) { val(0x10, dev[i].on); return true; }
  return false;
}
// Tell Hilo the names without being asked, so a changed link can show up later.
static void reportNames(int i) {
  for (uint16_t id : {5, 6, 1, 2}) {
    Buf b;
    b.u8(0x18); b.u8(dev[i].zseq++); b.u8(0x0A); b.u16(id);
    attr(i, 0, id, b);
    sendAps(i, 0x0000, dev[i].hubEp, 1, 0x0000, 0x0104, b);
  }
}
static int typeLen(uint8_t t) {
  if (t == 0x10 || t == 0x30) return 1;
  if (t == 0x31 || t == 0x38) return 2;
  if (t == 0x39) return 4;
  if (t == 0x3A || t == 0xF0) return 8;
  if ((t >= 0x08 && t <= 0x0F) || (t >= 0x18 && t <= 0x2F)) return (t & 7) + 1;
  return -1;
}
static void onZcl(int i, uint16_t src, uint8_t sep, uint16_t cl, const uint8_t *p, int n, bool bc) {
  if (n < 3) return;
  const uint8_t *e = p + n;
  uint8_t fc = p[0], st = 0;
  uint16_t mfr = 0;
  if (fc & 8) return;  // a server-to-client message, not for us
  if (fc & 4) { if (n < 5) return; mfr = LE16(p + 1); p += 2; }
  uint8_t tsn = p[1], cmd = p[2];
  p += 3;
  Buf b;
  auto hdr = [&](uint8_t type, uint8_t c) { b.n = 0; b.u8(type | 0x18 | (mfr ? 4 : 0)); if (mfr) b.u16(mfr); b.u8(tsn); b.u8(c); };
  auto tx = [&]() { if (!bc) sendAps(i, src, sep, 1, cl, 0x0104, b); };
  Serial.printf("[%d] %6lu hub: cluster 0x%04x %s 0x%02x:", i + 1, (unsigned long)millis(), cl, (fc & 3) ? "command" : "general", cmd);
  for (const uint8_t *q = p; q < e; q++) Serial.printf(" %02x", *q);
  Serial.println();
  if ((fc & 3) == 0) {
    if (cmd == 0x00) {  // read attributes
      if (cl == 0) reportSoon(i, 3000);  // the hub is finishing its setup
      hdr(0, 0x01);
      for (; p + 2 <= e && b.n < 50; p += 2) {
        uint16_t id = LE16(p);
        b.u16(id);
        int k = b.n;
        b.u8(0);
        if (mfr || !attr(i, cl, id, b)) { b.n = k; b.u8(0x86); }
      }
      tx(); return;
    }
    if (cmd == 0x02) {  // write attributes
      hdr(0, 0x04);
      bool any = false;
      while (p + 3 <= e && b.n < 60) {
        uint16_t id = LE16(p);
        int l = typeLen(p[2]);
        if (!(cl == 3 && id == 0)) { b.u8(0x88); b.u16(id); any = true; }
        if (l < 0) break;
        p += 3 + l;
      }
      if (!any) b.u8(0);
      tx(); return;
    }
    if (cmd == 0x06) {  // configure reporting
      hdr(0, 0x07);
      bool any = false;
      uint16_t rep[6];
      int nrep = 0;
      while (p + 8 <= e && b.n < 60) {
        if (p[0]) { p += 5; continue; }
        uint16_t id = LE16(p + 1), mx = LE16(p + 6);
        uint8_t t = p[3];
        int l = typeLen(t);
        bool discrete = t <= 0x1F || t == 0x30 || t == 0x31 || t == 0x41 || t == 0x42;
        Buf v;
        if (cl == 6 && id == 0 && !mfr) {
          if (mx && mx != 0xFFFF) { dev[i].tRepMax = (uint32_t)max<int>(mx, 30) * 1000; save(); }
          if (nrep < 6) rep[nrep++] = id;
        } else if (!mfr && attr(i, cl, id, v)) { if (nrep < 6) rep[nrep++] = id; }
        else { b.u8(0x86); b.u8(0); b.u16(id); any = true; }
        if (!discrete && l < 0) break;
        p += 8 + (discrete ? 0 : l);
      }
      if (!any) b.u8(0);
      tx();
      for (int k = 0; k < nrep && !bc; k++) {
        b.n = 0; b.u8(0x18); b.u8(dev[i].zseq++); b.u8(0x0A); b.u16(rep[k]);
        attr(i, cl, rep[k], b);
        tx();
      }
      return;
    }
    if (cmd == 0x08) {  // read reporting configuration
      hdr(0, 0x09);
      for (; p + 3 <= e && b.n < 50; p += 3) {
        uint16_t id = LE16(p + 1);
        bool k = cl == 6 && id == 0;
        b.u8(k ? 0 : 0x86); b.u8(0); b.u16(id);
        if (k) { b.u8(0x10); b.u16(0); b.u16(dev[i].tRepMax / 1000); }
      }
      tx(); return;
    }
    if (cmd == 0x0C && p + 3 <= e) {  // discover attributes
      static const uint16_t ids[] = {0, 1, 2, 3, 4, 5, 6, 7, 0x4000, 0xFFFD};
      uint16_t from = LE16(p);
      hdr(0, 0x0D);
      b.u8(1);
      for (uint16_t id : ids) { Buf t; if (id >= from && attr(i, cl, id, t)) { b.u16(id); b.u8(t.d[0]); } }
      tx(); return;
    }
    if (cmd == 0x0B || cmd == 0x0A || cmd == 0x01) return;
    st = 0x82;
  } else if (cl == 6) {
    if (cmd == 0 || cmd == 0x40) hubSet(i, false);
    else if (cmd == 1 || cmd == 0x41 || cmd == 0x42) hubSet(i, true);
    else if (cmd == 2) hubSet(i, !dev[i].on);
    else st = 0x81;
  } else if (cl == 3) {
    if (cmd == 1) return;
    if (cmd != 0 && cmd != 0x40) st = 0x81;
  } else if (cl == 4 && cmd <= 1 && p + 2 <= e) {  // groups are not supported: "table full" / "not found"
    hdr(1, cmd); b.u8(cmd ? 0x8B : 0x89); b.u16(LE16(p)); if (cmd) b.u8(0);
    tx(); return;
  } else if (cl == 4 && cmd == 2) {
    hdr(1, 2); b.u8(0); b.u8(0);
    tx(); return;
  } else if (!(cl == 4 && cmd == 4)) {
    st = (cl == 0 || cl == 4 || cl == 5) ? 0x81 : 0xC3;
  }
  if (bc || ((fc & 0x10) && st == 0)) return;
  hdr(0, 0x0B); b.u8(cmd); b.u8(st);
  tx();
}

// ---------------------------------------------------------------- APS: keys and delivery
static void onAps(int i, uint8_t *p, int n, uint16_t src, const uint8_t *srcIeee, bool nwkSec, bool bc);
static void onApsCmd(int i, const uint8_t *p, int n, bool enc, bool nwkSec) {
  if (i == 0 && p[0] == 0x0E && n > 9 + 6 && nwkSec) {  // sealed message for a device behind us
    for (int k = 1; k < NDEV; k++) if (!memcmp(p + 1, dev[k].eui, 8)) {
      Serial.printf("[%d] repeater passed on a sealed key message\n", k + 1);
      uint8_t c[128];
      memcpy(c, p + 9, n - 9);
      onAps(k, c, n - 9, 0, net.tc, false, false);
      return;
    }
    Serial.println("[1] sealed message for an unknown device");
    return;
  }
  if (i == 0 && p[0] == 0x07 && n >= 9 && nwkSec) {  // "remove this device behind you"
    for (int k = 1; k < NDEV; k++) if (!memcmp(p + 1, dev[k].eui, 8)) { dropDev(k, "hub told the repeater to remove this device"); return; }
  }
  if (i == 0 && p[0] == 0x05 && n >= 35 && p[1] == 1)  // key handed to us for a device behind us
    for (int k = 1; k < NDEV; k++) if (dev[k].st == WAITKEY && !memcmp(p + 19, dev[k].eui, 8)) i = k;
  Dev &d = dev[i];
  if (p[0] == 0x05 && enc && n >= 35 && p[1] == 1) {  // network key
    if (memcmp(p + 19, d.eui, 8) && !nwkSec) return;
    int s = 0;
    if (net.have[net.active]) s = net.seq[net.active] == p[18] ? net.active : !net.active;
    memcpy(net.key[s], p + 2, 16);
    net.seq[s] = p[18];
    net.have[s] = true;
    if (d.st == WAITKEY) {
      net.active = s;
      memcpy(net.tc, p + 27, 8);
      Serial.printf("[%d] JOINED: got the network key, address 0x%04x\n", i + 1, d.sh);
      d.st = INTERVIEW; d.tries = 0; lastJoin = millis() | 1; if (joinUntil) joinUntil = lastJoin + 900000; d.fastUntil = millis() + 30000; d.tState = d.tPoll = d.tReport = millis();
      save();
      if (i == 0) linkStatus();
      routeRecord(i);
      announce(i);
    } else save();
  } else if (p[0] == 0x05 && enc && n >= 34 && p[1] == 4 && d.st == WAITTCLK) {  // our own link key
    Serial.printf("[%d] hub sent our own link key\n", i + 1);
    if (memcmp(p + 18, d.eui, 8)) return;
    memcpy(d.tclk, p + 2, 16);
    uint8_t h[16];
    keyHash(d.tclk, 3, h);
    Buf b;
    b.u8(0x0F); b.u8(4); b.raw(d.eui, 8); b.raw(h, 16);
    d.st = WAITCONFIRM; d.tState = millis();
    save();
    sendApsCmd(i, b, false);
  } else if (p[0] == 0x10 && enc && n >= 3 && d.st == WAITCONFIRM) {
    Serial.printf("[%d] own link key %s\n", i + 1, p[1] ? "REJECTED" : "confirmed");
    d.st = READY;
    save();
  } else if (p[0] == 0x09 && n >= 2 && nwkSec) {  // switch to a new network key
    for (int s = 0; s < 2; s++) if (net.have[s] && net.seq[s] == p[1]) { net.active = s; save(); }
  } else if (p[0] != 0x05) {
    Serial.printf("[%d] APS command 0x%02x ignored\n", i + 1, p[0]);
  }
}
struct Seen { uint16_t a; uint8_t s, i; uint32_t t; };
struct SeenTab {
  Seen e[48] = {};
  uint8_t pos = 0;
  bool dup(uint16_t a, uint8_t s, uint8_t i, uint32_t win) {
    uint32_t now = millis() | 1;
    for (Seen &x : e) if (x.t && x.a == a && x.s == s && x.i == i && now - x.t < win) return true;
    e[pos++ % 48] = {a, s, i, now};
    return false;
  }
};
static void onAps(int i, uint8_t *p, int n, uint16_t src, const uint8_t *srcIeee, bool nwkSec, bool bc) {
  static SeenTab seen;
  Dev &d = dev[i];
  if (n < 2) return;
  uint8_t fc = p[0], type = fc & 3, mode = (fc >> 2) & 3, dep = 0, sep = 0, ctr;
  uint16_t cl = 0, prof = 0;
  int h;
  if (type == 1) { h = 2; ctr = p[1]; }
  else if (type == 0) {
    if (mode == 3 || (fc & 0x80) || n < 8) return;  // no groups, no fragments
    dep = p[1]; cl = LE16(p + 2); prof = LE16(p + 4); sep = p[6]; ctr = p[7]; h = 8;
  } else return;
  bool enc = fc & 0x20;
  uint8_t *m = p + h;
  int ml = n - h;
  if (enc) {
    if (ml < 9) return;
    uint8_t kid = (m[0] >> 3) & 3;
    bool ext = m[0] & 0x20;
    int ax = ext ? 13 : 5;
    if (ml < ax + 4) return;
    m[0] = (m[0] & 0xF8) | 5;
    uint8_t nn[13], cp[128];
    mkNonce(nn, ext ? m + 5 : (srcIeee ? srcIeee : net.tc), LE32(m + 1), m[0]);
    ml -= ax + 4;
    bool ok = false;
    for (int t = 0; t < 2 && !ok; t++) {
      const uint8_t *base = t ? DEFKEY : d.tclk;
      if (t && d.st > WAITTCLK) break;  // once we have our own key, stop accepting the public one
      uint8_t k[16];
      if (kid == 2) keyHash(base, 0, k);
      else if (kid == 3) keyHash(base, 2, k);
      else if (kid == 0) memcpy(k, base, 16);
      else return;
      memcpy(cp, m + ax, ml + 4);
      ok = ccm(false, k, nn, p, h + ax, cp, ml);
    }
    if (!ok) { Serial.printf("[%d] could not decrypt a key message (key type %d)\n", i + 1, kid); return; }
    memcpy(m + ax, cp, ml);
    m += ax;
  }
  if (!nwkSec && !(type == 1 && enc && d.st == WAITKEY)) return;
  if ((fc & 0x40) && !bc && nwkSec) {  // delivery receipt
    Buf b;
    if (type == 1) { b.u8(0x12); b.u8(ctr); }
    else { b.u8(0x02); b.u8(sep); b.u16(cl); b.u16(prof); b.u8(dep); b.u8(ctr); }
    sendNwk(i, src, false, b);
  }
  if (ml < 1) return;
  if (type == 1) { onApsCmd(i, m, ml, enc, nwkSec); return; }
  if (seen.dup(src, ctr, i, 6000)) return;
  if (dep == 0 && prof == 0) onZdo(i, src, cl, m, ml, bc);
  else if ((dep == 1 || dep == 0xFF) && prof == 0x0104) onZcl(i, src, sep, cl, m, ml, bc);
}

// ---------------------------------------------------------------- NWK
struct Peer { uint8_t e[8], q; uint32_t c, t; };
static bool replay(const uint8_t *eui, uint32_t c, uint8_t seq) {
  static Peer tab[24];
  int old = 0;
  for (int k = 0; k < 24; k++) {
    Peer &x = tab[k];
    if (x.t && !memcmp(x.e, eui, 8)) {
      if (x.q == seq && c <= x.c) return true;
      x.q = seq; x.c = c; x.t = millis() | 1;
      return false;
    }
    if (x.t < tab[old].t) old = k;
  }
  memcpy(tab[old].e, eui, 8);
  tab[old].q = seq; tab[old].c = c; tab[old].t = millis() | 1;
  return false;
}
static void onNwk(uint8_t *p, int n) {
  static SeenTab bseen;
  if (n < 10) return;
  uint16_t fc = LE16(p), dst = LE16(p + 2), src = LE16(p + 4);
  if (((fc >> 2) & 15) != 2) return;
  uint8_t seq = p[7];
  int h = 8;
  const uint8_t *si = nullptr;
  if (fc & 0x0800) h += 8;
  if (fc & 0x1000) { si = p + h; h += 8; }
  if (fc & 0x0100) h++;
  if (fc & 0x0400) { if (h >= n) return; h += 2 + 2 * p[h]; }
  if (h >= n) return;
  bool sec = fc & 0x200;
  uint8_t *m = p + h;
  int ml = n - h;
  if (sec) {
    if (ml < 19 || (m[0] & 0x38) != 0x28) return;
    int s = -1;
    for (int k = 0; k < 2; k++) if (net.have[k] && net.seq[k] == m[13]) s = k;
    if (s < 0) return;
    m[0] = (m[0] & 0xF8) | 5;
    uint8_t nn[13];
    mkNonce(nn, m + 5, LE32(m + 1), m[0]);
    ml -= 18;
    if (!ccm(false, net.key[s], nn, p, h + 14, m + 14, ml)) return;
    if (replay(m + 5, LE32(m + 1), m[13])) return;
    m += 14;
  }
  for (int i = 0; i < NDEV; i++)
    if (dev[i].st == WAITKEY && dst == dev[i].sh) Serial.printf("[%d] received %d bytes from 0x%04x, %s\n", i + 1, n, src, sec ? "network-encrypted" : "not network-encrypted");
  bool bc = dst >= 0xFFF8;
  if (bc && dst != 0xFFFF && dst != 0xFFFD && dst != 0xFFFC) return;
  if (bc && bseen.dup(src, seq, 0xFF, 9000)) return;
  if (sec && (fc & 3) == 1 && ml >= 1 && dev[0].st >= INTERVIEW) {
    if (m[0] == 0x01 && ml >= 6 && src == dev[0].parent) {  // hub is looking for a route
      uint16_t want = LE16(m + 3);
      if ((m[1] >> 3) & 3) {
        Serial.println("[1] hub asked everyone to report their route");
        for (int k = 0; k < NDEV; k++) if (dev[k].st >= INTERVIEW) routeRecord(k);
      } else for (int k = 0; k < NDEV; k++) if (dev[k].st >= WAITKEY && dev[k].sh == want) {
        Serial.printf("[%d] hub asked for a route to this device, answered\n", k + 1);
        routeReply(m[2], src, want);
      }
      return;
    }
    if (m[0] == 0x08) {  // link status
      if (src == dev[0].parent)
        for (int k = 0, c = m[1] & 31; k < c && 5 + 3 * k <= ml; k++) if (LE16(m + 2 + 3 * k) == dev[0].sh) {
          uint8_t cost = m[4 + 3 * k] & 7;
          if (!hubCost && cost) Serial.println("[1] hub lists us as a neighbouring repeater");
          hubCost = cost;
        }
      return;
    }
    if (m[0] == 0x03 && ml >= 4) Serial.printf("[1] network status 0x%02x about 0x%04x\n", m[1], LE16(m + 2));
  }
  for (int i = 0; i < NDEV; i++) {
    Dev &d = dev[i];
    if (dst == 0xFFFC && i) break;  // routers only
    if (d.st == IDLE || src == d.sh || (!bc && dst != d.sh)) continue;
    if (!sec && d.st != WAITKEY) continue;
    uint8_t c[128];
    memcpy(c, m, ml);
    if ((fc & 3) == 0) onAps(i, c, ml, src, si, sec, bc);
    else if (sec && ml >= 2 && c[0] == 0x04 && (c[1] & 0x40) && (src == d.parent || src == 0)) dropDev(i, "told to leave the network");
  }
}

// ---------------------------------------------------------------- MAC
struct Beacon { bool ok, room; uint16_t pan, addr; uint8_t ch, epid[8]; int8_t rssi; };
static Beacon best;
static uint8_t scanCh;
static uint32_t nextScan;
static int beacons, assocDev = -1, assocRes;
static uint16_t wantPan = 0xFFFF;   // only this network may be joined
static uint8_t wantCh = 0;          // its channel, once heard

static void onFrame(RxFrame &r) {
  uint8_t *p = r.d;
  int n = r.len, i = 3;
  uint16_t fc = LE16(p), dp = 0xFFFF, da = 0xFFFF, sp, sa = 0;
  int type = fc & 7, dm = (fc >> 10) & 3, sm = (fc >> 14) & 3;
  const uint8_t *de = nullptr;
  if (((fc >> 12) & 3) > 1 || (fc & 8)) return;
  if (dm) { dp = LE16(p + i); i += 2; if (dm == 3) { de = p + i; i += 8; } else { da = LE16(p + i); i += 2; } }
  sp = dp;
  if (sm) {
    if (!(fc & 0x40)) { sp = LE16(p + i); i += 2; }
    if (sm == 2) { sa = LE16(p + i); i += 2; } else i += 8;
  }
  if (i >= n) return;
  if (type == 0 && scanCh && sm == 2 && n >= i + 4 + 11) {
    uint16_t sf = LE16(p + i);
    uint8_t *z = p + i + 4;
    if ((p[i + 2] & 7) || p[i + 3] || z[0] != 0) return;  // not a Zigbee beacon
    beacons++;
    bool permit = sf & 0x8000, room = z[2] & 0x04;  // room for a repeater
    if (sp == wantPan) wantCh = scanCh;
    if (!joinUntil || sp == wantPan) Serial.printf("  beacon: channel %d, PAN 0x%04x, from 0x%04x, signal %d%s%s\n", scanCh, sp, sa, r.rssi, permit ? ", OPEN" : "", room ? "" : ", no room for a repeater");
    if (net.known && memcmp(net.epid, z + 3, 8)) return;
    // Prefer a parent with room, but still ask a "full" one: it may remember this
    // switch and give its old place back. If not, it simply refuses.
    if (permit && sp == wantPan && (!best.ok || (room && !best.room) || (room == best.room && r.rssi > best.rssi))) {
      best.room = room;
      best.ok = true; best.pan = sp; best.addr = sa; best.ch = scanCh; best.rssi = r.rssi;
      memcpy(best.epid, z + 3, 8);
    }
  } else if (type == 3 && p[i] == 2 && de && assocDev >= 0 && n >= i + 4 && !memcmp(de, dev[assocDev].eui, 8)) {
    assocRes = p[i + 3];
    if (assocRes == 0) { 
      Dev &d = dev[assocDev];
      d.sh = LE16(p + i + 1);
      memcpy(d.tclk, DEFKEY, 16);
      d.st = WAITKEY;  // the hub may send the key within milliseconds
      d.tState = millis();
      setSlot(assocDev);
    }
  } else if (type == 1 && net.known && dp == net.pan) {
    if (sm == 2 && sa == dev[0].parent) {
      hubRssi = r.rssi;
      rssiMin = rxHub ? min(rssiMin, (int)r.rssi) : r.rssi;
      rssiMax = rxHub ? max(rssiMax, (int)r.rssi) : r.rssi;
      rssiSum += r.rssi; rxHub++;
    }
    onNwk(p + i, n - i);
  }
}
static void pump(uint32_t ms) {
  static RxFrame r;
  uint32_t t0 = millis();
  do {
    while (xQueueReceive(rxq, &r, pdMS_TO_TICKS(2))) onFrame(r);
  } while (millis() - t0 < ms);
}

// ---------------------------------------------------------------- joining
static void scan() {
  int one = net.known ? net.ch : (joinUntil ? wantCh : 0), from = one ? one : 11, to = one ? one : 26;
  for (int c = from; c <= to; c++) {
    esp_ieee802154_set_channel(c);
    esp_ieee802154_receive();
    applySlots();
    scanCh = c;
    Buf b;
    b.u16(0x0803); b.u8(macSeq++); b.u16(0xFFFF); b.u16(0xFFFF); b.u8(7);  // beacon request
    radioTx(b.d, b.n);
    pump(130);
    if (joinUntil && !best.ok) { b.d[2] = macSeq++; radioTx(b.d, b.n); pump(130); }
  }
  scanCh = 0;
}
// Print every Zigbee network in range, so the owner can find their hub's PAN ID.
static void listNetworks() {
  if (net.known) { Serial.printf("Already paired with PAN 0x%04x\n", net.pan); return; }
  uint32_t was = joinUntil;
  joinUntil = 0;  // look only, on every channel
  beacons = 0;
  Serial.println("Zigbee networks nearby:");
  scan();
  Serial.printf("End of list, %d answers. PAN is the value for pan_id\n", beacons);
  joinUntil = was;
}
static void tryJoin(int i) {
  Dev &d = dev[i];
  best.ok = false;
  beacons = 0;
  scan();
  nextScan = millis() + 1500;
  d.tState = millis();
  if (!best.ok) return;
  bool first = !net.known;
  if (first) { net.known = true; net.pan = best.pan; net.ch = best.ch; memcpy(net.epid, best.epid, 8); }
  esp_ieee802154_set_channel(net.ch);
  esp_ieee802154_receive();
  d.parent = best.addr;
  d.sh = 0xFFFF;
  applySlots();
  Serial.printf("[%d] joining PAN 0x%04x on channel %d through 0x%04x\n", i + 1, net.pan, net.ch, d.parent);
  Buf b;
  b.u16(0xC823); b.u8(macSeq++); b.u16(net.pan); b.u16(d.parent); b.u16(0xFFFF); b.raw(d.eui, 8); b.u8(1); b.u8(CAP(i));
  assocDev = i;
  assocRes = -1;
  bool ok = radioTx(b.d, b.n);
  if (ok) pump(400);
  for (int t = 0; ok && t < 8 && assocRes < 0; t++) { macPoll(i, true); pump(150); }
  assocDev = -1;
  if (assocRes != 0) {
    Serial.printf("[%d] join failed: %s, status %d\n", i + 1, ok ? "request was received" : "no acknowledgement", assocRes);
    d.sh = 0xFFFF;
    d.tState = millis() + (assocRes > 0 ? 60000 : 5000);  // refused: do not pester the hub
    if (first) memset(&net, 0, sizeof net);
    applySlots();
    return;
  }
  Serial.printf("[%d] accepted as 0x%04x (%s)\n", i + 1, d.sh, stateName[d.st]);
}
// Bring a device in behind the repeater. Nothing goes on the air for it except
// the repeater telling the hub about it.
static void joinBehind(int i) {
  Dev &d = dev[i];
  best.ok = false;
  scan();
  nextScan = millis() + 3000;
  if (!best.ok) return;  // the hub is not accepting devices now
  while (!d.keepSh) {
    d.keepSh = 0x1000 + esp_random() % 0xE000;
    for (int k = 0; k < NDEV; k++) if (k != i && (dev[k].sh == d.keepSh || dev[k].keepSh == d.keepSh)) d.keepSh = 0;
  }
  d.sh = d.keepSh;  // same address every time, so the hub is not confused by old ones
  d.quick = 0;
  memcpy(d.tclk, DEFKEY, 16);
  d.st = WAITKEY;
  d.tState = millis();
  static int attempt = 0;
  bool enc = attempt++ % 2 == 0;
  Serial.printf("[%d] joining behind the repeater as 0x%04x (%s request)\n", i + 1, d.sh, enc ? "sealed" : "plain");
  updateDevice(i, enc);
}
// Take a switch that is no longer linked out of the network.
static void leaveHub(int i) {
  Serial.printf("[%d] not linked any more, leaving Hilo\n", i + 1);
  Buf b;
  b.u8(0x04); b.u8(0x00);  // "I am leaving", will not come back
  sendNwk(i, 0xFFFD, true, b, true);
  updateDevice(i, true, 2);  // the repeater confirms it: "device left"
  clearDev(i);
  save();
}
static void runDev(int i) {
  Dev &d = dev[i];
  uint32_t now = millis();
  if (i && !linked[i]) {
    static uint32_t last = 0;
    if (d.st != IDLE && dev[0].st == READY && now > 8000 && now - last > 1000) { last = now; leaveHub(i); }
    return;
  }
  if (d.rejoinAt) {
    if ((int32_t)(now - d.rejoinAt) < 0) return;
    d.rejoinAt = 0;
    Serial.printf("[%d] %6lu rejoining with its existing key\n", i + 1, (unsigned long)now);
    updateDevice(i, true, 0);
    routeRecord(i);
    announce(i);
    if (d.st != READY) { d.st = INTERVIEW; d.tries = 0; d.tState = millis(); }
    lastJoin = millis() | 1;
    return;
  }
  switch (d.st) {
    case IDLE:
      if (!joinUntil) return;
      if (now > joinUntil) { joinUntil = 0; Serial.println("Stopped looking (time limit)"); return; }
      for (int k = 0; k < NDEV; k++) if (dev[k].st > IDLE && dev[k].st < READY) return;  // one at a time
      if ((int32_t)(now - nextScan) < 0 || (lastJoin && now - lastJoin < 25000)) return;  // let the hub finish with the last one
      if ((int32_t)(now - d.tState) >= 0) { if (i == 0) tryJoin(0); else if (dev[0].st == READY) joinBehind(i); }
      return;
    case WAITKEY:
      if (i == 0 && now - d.tPoll > 500) { d.tPoll = now; macPoll(i, false); }
      if (now - d.tState > 10000) { dropDev(i, "no usable network key received"); d.tState = millis() + 3000; }
      return;
    case INTERVIEW:
      if (now - d.tState < 1500) return;
      if (d.tries++ >= 4) { Serial.printf("[%d] hub gave no own link key, carrying on\n", i + 1); d.st = READY; save(); return; }
      { Buf b; b.u8(8); b.u8(4); d.st = WAITTCLK; d.tState = now; bool ok = sendApsCmd(i, b, true); Serial.printf("[%d] %6lu asked hub for own link key%s\n", i + 1, (unsigned long)millis(), ok ? "" : " (send failed)"); }
      return;
    case WAITTCLK:
      if (now - d.tState > 5000) { d.st = INTERVIEW; d.tState = now; }
      return;
    case WAITCONFIRM:
      if (now - d.tState > 5000) { Serial.printf("[%d] link key was not confirmed\n", i + 1); d.st = READY; save(); }
      return;
    case READY:
      if (now - d.tPoll > (i ? 60000 : 15000)) { d.tPoll = now; if (i) routeRecord(i); else linkStatus(); }
      if (d.repN && (int32_t)(now - d.repAt) >= 0) { d.repN--; d.repAt = now + 10000; reportOnOff(i); if (!d.repN) reportNames(i); }
      if (now - d.tReport > d.tRepMax) reportOnOff(i);
      return;
  }
}
static void status() {
  if (net.known) Serial.printf("Network: PAN 0x%04x, channel %d\n", net.pan, net.ch);
  else Serial.println("Network: none");
  radioStats();
  char lost[80] = {0};
  if (prefs.getBytes("why", lost, sizeof lost - 1)) Serial.printf("Last lost pairing: %s\n", lost);
  for (int i = 0; i < NDEV; i++) {
    if (i && !linked[i] && dev[i].st == IDLE) continue;
    Serial.printf("Switch %2d: ", i + 1);
    for (int k = 7; k >= 0; k--) Serial.printf("%02x%s", dev[i].eui[k], k ? ":" : "");
    Serial.printf(", 0x%04x, %s, %s\n", dev[i].sh, stateName[dev[i].st], dev[i].on ? "ON" : "OFF");
  }
}
#endif  // HILO_ZIGBEE_IMPL
