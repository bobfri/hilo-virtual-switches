#include "hilo_zigbee.h"
#include "driver/gpio.h"
#include "esp_coexist.h"
#define HILO_ZIGBEE_IMPL
#include "zb3_rx.h"

static_assert(NDEV == esphome::hilo_zigbee::MAX_SWITCHES, "switch counts differ");

namespace {

enum What : uint8_t { SET, STATUS, SEARCH, FORGET, LIST };
struct TaskCmd { uint8_t what, i; bool on; };
QueueHandle_t taskq;
uint16_t cfgPan = 0xFFFF;
const gpio_num_t BOOT_PIN = GPIO_NUM_9;

// All Zigbee work happens in this task, so Wi-Fi and Home Assistant cannot stall it.
void zigbeeTask(void *) {
  bool ok = selfTest();
  Serial.printf("Encryption self-test: %s\n", ok ? "PASS" : "FAIL");
  if (!ok || !prefs.begin("rtr")) { Serial.println("Zigbee not started"); vTaskDelete(nullptr); return; }
  load();

  uint8_t mac[8] = {0};
  esp_read_mac(mac, ESP_MAC_IEEE802154);
  for (int i = 0; i < NDEV; i++) {  // from the chip's own address, so every board is different
    for (int k = 0; k < 8; k++) dev[i].eui[k] = mac[7 - k];
    dev[i].eui[7] |= 2;
    dev[i].eui[0] += 0x20 + i;
  }

  esp_ieee802154_enable();
  esp_err_t err = esp_coex_wifi_i154_enable();
  Serial.printf("Sharing the radio with Wi-Fi: %s\n", esp_err_to_name(err));
  // Leave the Wi-Fi/Zigbee priorities at their defaults: raising Zigbee's stopped Wi-Fi
  // from finding its network. radioTx() waits and retries when Wi-Fi has the radio.
  esp_ieee802154_set_promiscuous(false);
  esp_ieee802154_set_coordinator(false);
  esp_ieee802154_set_rx_when_idle(true);
  esp_ieee802154_set_channel(net.known ? net.ch : 11);
  esp_ieee802154_receive();
  applySlots();
  status();
  for (int i = 0; i < NDEV; i++) {
    if (dev[i].st != READY || (i && !linked[i])) continue;
    if (i == 0) linkStatus();
    routeRecord(i);
    announce(i);
    reportSoon(i, 5000 + 300 * i);
    dev[i].tPoll = dev[i].tReport = millis();
  }
  auto look = [] {
    wantPan = net.known ? net.pan : (cfgPan != 0xFFFF ? cfgPan : prefs.getUShort("pan", 0xFFFF));
    if (net.known) wantCh = net.ch;
    if (wantPan == 0xFFFF) { Serial.println("Not paired. Set pan_id so that only your own hub is joined"); return; }
    joinUntil = (millis() + 900000) | 1;
    Serial.printf("Unpaired switches will join only PAN 0x%04x\n", wantPan);
  };
  look();

  uint32_t down = 0, tStats = millis();
  for (;;) {
    pump(5);
    if (millis() - tStats > 30000) { tStats = millis(); radioStats(); }
    for (int i = 0; i < NDEV; i++) runDev(i);
    TaskCmd c;
    while (xQueueReceive(taskq, &c, 0)) {
      if (c.what == SET && dev[c.i].on != c.on) setOn(c.i, c.on);
      if (c.what == STATUS) status();
      if (c.what == SEARCH) look();
      if (c.what == FORGET) forgetAll();
      if (c.what == LIST) listNetworks();
    }
    if (gpio_get_level(BOOT_PIN)) down = 0;
    else if (!down) down = millis() | 1;
    else if (millis() - down > 3000) forgetAll();
  }
}

}  // namespace

namespace esphome::hilo_zigbee {

static const char *const TAG = "hilo_zigbee";

void HiloZigbee::setup() {
  cfgPan = this->pan_;
  for (int i = 0; i < MAX_SWITCHES; i++) {
    modelName[i] = this->model_[i];
    linked[i] = this->sw_[i] != nullptr;
  }
  rxq = xQueueCreate(40, sizeof(RxFrame));
  txSem = xSemaphoreCreateBinary();
  hubq = xQueueCreate(32, sizeof(HubCmd));
  taskq = xQueueCreate(32, sizeof(TaskCmd));
  gpio_config_t io = {};
  io.pin_bit_mask = 1ULL << BOOT_PIN;
  io.mode = GPIO_MODE_INPUT;
  io.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&io);
  if (!rxq || !txSem || !hubq || !taskq || xTaskCreate(zigbeeTask, "hilo_zigbee", 8192, nullptr, 5, nullptr) != pdPASS)
    this->mark_failed();
}

void HiloZigbee::loop() {
  uint32_t now = ::millis();
  HubCmd c;
  while (xQueueReceive(hubq, &c, 0)) {  // Hilo -> Home Assistant
    switch_::Switch *sw = this->sw_[c.i];
    if (sw == nullptr) continue;
    ESP_LOGI(TAG, "Hilo turned switch %d %s", c.i + 1, c.on ? "ON" : "OFF");
    this->waiting_[c.i] = true;
    this->wait_until_[c.i] = now + 15000;  // Z-Wave dimmers can take 10 s to report
    if (c.on) sw->turn_on(); else sw->turn_off();
  }
  if (now - this->last_sync_ < 50) return;
  this->last_sync_ = now;
  for (int i = 0; i < MAX_SWITCHES; i++) {  // Home Assistant -> Hilo
    switch_::Switch *sw = this->sw_[i];
    if (sw == nullptr || !sw->has_state()) continue;
    if (sw->state == dev[i].on) { this->waiting_[i] = this->differs_[i] = false; continue; }
    if (!this->differs_[i]) { this->differs_[i] = true; continue; }  // must still differ at the next check
    if (this->waiting_[i] && (int32_t) (now - this->wait_until_[i]) < 0) continue;
    if (this->waiting_[i]) ESP_LOGW(TAG, "Home Assistant did not confirm switch %d, putting Hilo back", i + 1);
    this->waiting_[i] = true;  // give the Zigbee task time to apply it
    this->wait_until_[i] = now + 1000;
    this->send_(SET, i, sw->state);
  }
}

void HiloZigbee::send_(uint8_t what, uint8_t i, bool on) {
  TaskCmd c = {what, i, on};
  xQueueSend(taskq, &c, 0);
}
void HiloZigbee::print_status() { this->send_(STATUS); }
void HiloZigbee::search() { this->send_(SEARCH); }
void HiloZigbee::list_networks() { this->send_(LIST); }
void HiloZigbee::forget_network() { this->send_(FORGET); }

void HiloZigbee::dump_config() {
  int n = 0;
  for (auto *sw : this->sw_) n += sw != nullptr;
  ESP_LOGCONFIG(TAG, "Hilo Zigbee: %d of %d switches linked to Home Assistant", n, MAX_SWITCHES);
}

}  // namespace esphome::hilo_zigbee
