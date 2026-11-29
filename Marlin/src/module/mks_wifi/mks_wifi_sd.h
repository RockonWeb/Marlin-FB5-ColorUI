// GPL-3.0-or-later. FB4S_WIFI FatFs / DMA port for STM32F103.
#pragma once
#include "mks_wifi.h"
void mks_wifi_start_file_upload(ESP_PROTOC_FRAME *packet);
bool sergey_wifi_lookup(const char *name,char *sfn,size_t cap);
void sergey_wifi_delete(const char *name);
