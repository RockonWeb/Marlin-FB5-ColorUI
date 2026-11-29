// GPL-3.0-or-later. Compatibility layer for Sergey1560/Marlin_FB4S FB4S_WIFI.
#pragma once
#include "../../inc/MarlinConfig.h"

#if ENABLED(SERGEY_MKS_WIFI)
#define WIFI_TOTAL_NUMBER 20
#define AP_MODEL 1
#define STA_MODEL 2
struct mks_wifi_settings_t {
  uint8_t ssid[32], key[64], mode;
};
static_assert(sizeof(mks_wifi_settings_t) == 97, "Keep the previous WiFi EEPROM record layout");
struct SergeyWifiList {
  int8_t getNameNum;
  uint8_t wifiName[WIFI_TOTAL_NUMBER][33];
  uint8_t wifiConnectedName[33];
};
struct SergeyIp { char ip_addr[16]; };
enum SergeyLink : uint8_t { WIFI_NOT_CONFIG, WIFI_CONNECTED, WIFI_EXCEPTION, WIFI_WAIT_TRANS_START, WIFI_TRANS_FILE };
extern mks_wifi_settings_t mks_wifi;
extern SergeyWifiList wifi_list;
extern SergeyIp ipPara;
extern volatile SergeyLink wifi_link_state;
extern char wifi_firm_ver[20];
extern bool sergey_wifi_ready, sergey_transfer_active;
void mks_wifi_init();
uint8_t mks_wifi_input(uint8_t data);
void mks_wifi_out_add(uint8_t *data, uint32_t size);
void mks_wifi_reset_settings();
void mks_wifi_apply_settings();
void get_wifi_list_command_send();
void sergey_wifi_reconnect();
bool sergey_wifi_dispatch();
void sergey_wifi_report_state(bool force = false);
bool sergey_wifi_cold_idle(bool require_empty_queue = true);
void sergey_wifi_reject(const char *reason);
bool sergey_wifi_install_staged();
#endif
