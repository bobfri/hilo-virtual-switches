#pragma once
#include "esphome/components/switch/switch.h"
#include "esphome/core/component.h"

namespace esphome::hilo_zigbee {

static constexpr int MAX_SWITCHES = 25;

// Shows Home Assistant switches in Hilo, through one Zigbee repeater with
// virtual switches behind it.
class HiloZigbee : public Component {
 public:
  void set_pan_id(uint16_t pan) { this->pan_ = pan; }
  void set_switch(int i, switch_::Switch *sw) { this->sw_[i] = sw; }
  void set_model(int i, const char *name) { this->model_[i] = name; }
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  void print_status();    // list every switch in the log
  void search();          // look for the hub for 15 more minutes
  void list_networks();   // log nearby Zigbee networks (only while unpaired)
  void forget_network();  // drop the pairing and restart

 protected:
  void send_(uint8_t what, uint8_t i = 0, bool on = false);
  uint16_t pan_{0xFFFF};
  switch_::Switch *sw_[MAX_SWITCHES]{};
  const char *model_[MAX_SWITCHES]{};
  uint32_t wait_until_[MAX_SWITCHES]{};  // Hilo asked for a change that HA has not confirmed yet
  bool waiting_[MAX_SWITCHES]{};
  bool differs_[MAX_SWITCHES]{};
  uint32_t last_sync_{0};
};

}  // namespace esphome::hilo_zigbee
