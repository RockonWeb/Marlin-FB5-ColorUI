// GPL-3.0-or-later. Port of Sergey1560 FB4S_WIFI network packet dispatch.
#include "mks_wifi.h"
#include "sergey_port.h"
#include "mks_wifi_sd.h"
#include "../../lcd/marlinui.h"
#include "../../module/temperature.h"
#include "../../module/planner.h"
#include "../../module/printcounter.h"
#include "../../gcode/parser.h"
#include "../../sd/cardreader.h"

#if ENABLED(SERGEY_MKS_WIFI)
mks_wifi_settings_t mks_wifi;
SergeyWifiList wifi_list;
SergeyIp ipPara;
volatile SergeyLink wifi_link_state = WIFI_NOT_CONFIG;
char wifi_firm_ver[20];
bool sergey_wifi_ready = false, sergey_transfer_active = false;
static bool pending_config;
static millis_t config_deadline;

void mks_wifi_reset_settings() {
  memset(&mks_wifi, 0, sizeof(mks_wifi));
  mks_wifi.mode = STA_MODEL;
}

// Same network configuration frame as FB4S_WIFI: mode, SSID length,
// SSID, key length, key. Keep credentials separate from the serial line buffer.
void mks_wifi_apply_settings() {
  if (!sergey_wifi_ready || sergey_transfer_active) return;
  const size_t sn = strnlen((const char*)mks_wifi.ssid, sizeof(mks_wifi.ssid));
  const size_t pn = strnlen((const char*)mks_wifi.key, sizeof(mks_wifi.key));
  if (!sn || sn >= sizeof(mks_wifi.ssid) || pn >= sizeof(mks_wifi.key)) return;
  uint8_t data[98], frame[103];
  data[0] = mks_wifi.mode == AP_MODEL ? AP_MODEL : STA_MODEL;
  data[1] = sn;
  memcpy(data + 2, mks_wifi.ssid, sn);
  data[2 + sn] = pn;
  memcpy(data + 3 + sn, mks_wifi.key, pn);
  // Build the small frame directly: the donor builder clears a full 1034-byte buffer.
  const uint16_t n = 3 + sn + pn;
  frame[0] = ESP_PROTOC_HEAD; frame[1] = ESP_TYPE_NET;
  frame[2] = uint8_t(n); frame[3] = uint8_t(n >> 8);
  memcpy(frame + 4, data, n); frame[4 + n] = ESP_PROTOC_TAIL;
  pending_config = true;
  config_deadline = millis() + 30000UL;
  wifi_link_state = WIFI_NOT_CONFIG;
  mks_wifi_send(frame, n + 4); // Donor API counts through the tail (inclusive).
  memset(data, 0, sizeof(data)); memset(frame, 0, sizeof(frame));
}

void get_wifi_list_command_send() {
  if (!sergey_wifi_ready || sergey_transfer_active) return;
  uint8_t frame[] = { ESP_PROTOC_HEAD, 7, 0, 0, ESP_PROTOC_TAIL };
  mks_wifi_send(frame, 4);
}

void sergey_wifi_reconnect() {
  if (sergey_transfer_active) return;
  pending_config = false;
  wifi_link_state = WIFI_NOT_CONFIG;
  ipPara.ip_addr[0] = 0;
  mks_wifi_init();
}

static void network_report(const uint8_t *p, const uint16_t n) {
  if (n < 9) return;
  const SergeyLink before = wifi_link_state;
  char old_ip[16]; memcpy(old_ip, ipPara.ip_addr, sizeof(old_ip));
  snprintf(ipPara.ip_addr, sizeof(ipPara.ip_addr), "%u.%u.%u.%u", p[0], p[1], p[2], p[3]);
  wifi_link_state = p[6] == ESP_NET_WIFI_CONNECTED ? WIFI_CONNECTED : p[6] == ESP_NET_WIFI_EXCEPTION ? WIFI_EXCEPTION : WIFI_NOT_CONFIG;
  const uint8_t sn = p[8];
  if (sn > 32 || size_t(9 + sn) >= n) return;
  const uint8_t pn = p[9 + sn];
  if (pn > 64 || size_t(10 + sn + pn) > n) return;
  memset(wifi_list.wifiConnectedName, 0, sizeof(wifi_list.wifiConnectedName));
  memcpy(wifi_list.wifiConnectedName, p + 9, sn);
  if (pending_config && (p[7] == mks_wifi.mode && sn == strnlen((char*)mks_wifi.ssid,32) && pn == strnlen((char*)mks_wifi.key,64)
      && !memcmp(p+9,mks_wifi.ssid,sn) && !memcmp(p+10+sn,mks_wifi.key,pn))) pending_config = false;
  if (pending_config && ELAPSED(millis(), config_deadline)) pending_config = false;
  if (!pending_config && sn < sizeof(mks_wifi.ssid) && pn < sizeof(mks_wifi.key)) {
    memset(mks_wifi.ssid,0,sizeof(mks_wifi.ssid)); memset(mks_wifi.key,0,sizeof(mks_wifi.key));
    memcpy(mks_wifi.ssid,p+9,sn); memcpy(mks_wifi.key,p+10+sn,pn);
    mks_wifi.mode = p[7] == AP_MODEL ? AP_MODEL : STA_MODEL;
  }
  // Optional extension to the module report. Check each variable-length field.
  size_t off = 10u + sn + pn;
  if (off + 2 <= n) {
    const uint8_t host_len = p[off+1]; off += 2u + host_len + 2u;
    if (off < n) {
      const uint8_t id_len = p[off++]; off += id_len;
      if (off < n) {
        const uint8_t version_len = p[off++];
        if (version_len < sizeof(wifi_firm_ver) && off + version_len <= n) {
          memset(wifi_firm_ver,0,sizeof(wifi_firm_ver)); memcpy(wifi_firm_ver,p+off,version_len);
        }
      }
    }
  }
  if (wifi_link_state == WIFI_CONNECTED && (before != WIFI_CONNECTED || strcmp(old_ip,ipPara.ip_addr))) {
    char text[24]; snprintf(text,sizeof(text),"IP %s",ipPara.ip_addr);
    if (!marlin.printingIsActive()) ui.set_status(text,true);
  }
}

static void scan_report(const uint8_t *p, const uint16_t n) {
  if (!n || p[0] > WIFI_TOTAL_NUMBER) return;
  size_t off=1;
  for (uint8_t i=0;i<p[0];++i) { if(off>=n || p[off]>32 || off+2u+p[off]>n) return; off+=2u+p[off]; }
  wifi_list.getNameNum=0; off=1;
  for (uint8_t i=0;i<p[0];++i) {
    const uint8_t len=p[off++];
    bool duplicate=!len;
    for (uint8_t j=0;j<wifi_list.getNameNum;++j)
      if (strlen((char*)wifi_list.wifiName[j])==len && !memcmp(wifi_list.wifiName[j],p+off,len)) duplicate=true;
    if(!duplicate) { auto &name=wifi_list.wifiName[wifi_list.getNameNum++]; memset(name,0,sizeof(name)); memcpy(name,p+off,len); }
    off+=len+1;
  }
  ui.refresh();
}

// Sergey1560 dispatch: NET, GCODE, FILE_FIRST, FILE_FRAGMENT, WIFI_LIST.
// G-code is submitted to the modern queue with serial port index 1 (USART1).
// Keep the ESP print-state cache independent of the G-code queue.
// M23 alone opens a file; that does not mean a print is paused.
void sergey_wifi_report_state(const bool force) {
  if (!sergey_wifi_ready || sergey_transfer_active) return;
  const uint8_t state = print_job_timer.isPaused() && card.isPaused() ? 2
                      : card.isPrinting() ? 1 : 0;
  static uint8_t last_state = 255;
  static millis_t next_report = 0;
  const millis_t now = millis();
  const bool changed = state != last_state;
  if (!force && !changed && PENDING(now, next_report)) return;
  const char * const name = state == 2 ? "PAUSE" : state == 1 ? "PRINTING" : "IDLE";
  // Build a complete donor text-response frame locally, without touching
  // the partially accumulated serial line or the G-code ring buffer.
  uint8_t frame[32];
  const int len = snprintf((char*)frame + 4, sizeof(frame) - 5, "M997 %s\r\n", name);
  if (len <= 0 || len >= int(sizeof(frame) - 5)) return;
  frame[0] = ESP_PROTOC_HEAD;
  frame[1] = ESP_TYPE_FILE_FIRST;
  frame[2] = uint8_t(len);
  frame[3] = uint8_t(len >> 8);
  frame[4 + len] = ESP_PROTOC_TAIL;
  mks_wifi_send(frame, uint16_t(4 + len));
  next_report = now + 5000UL;
  last_state = state;
  if (changed) {
    PORT_REDIRECT(SERIAL_PORTMASK(0));
    SERIAL_ECHOLNPGM("[WiFi state] report M997 ", name);
  }
}

void mks_wifi_parse_packet(ESP_PROTOC_FRAME *packet) {
  const uint8_t *p=packet->data; const uint16_t n=packet->dataLen;
  switch (packet->type) {
    case ESP_TYPE_NET: network_report(p,n); break;
    case ESP_TYPE_GCODE: {
      static char line[MAX_CMD_SIZE]; static uint16_t used=0; static bool invalid=false;
      for(uint16_t i=0;i<n;++i) {
        const uint8_t c=p[i];
        if(c=='\r' || c=='\n') {
          if(!invalid && used) {
            line[used]=0;
            if (!strcmp(line, "M997"))
              sergey_wifi_report_state(true);
            else if(!queue.ring_buffer.enqueue(line,false,serial_index_t(1))) {
              uint8_t busy[]="busy: processing\n"; mks_wifi_out_add(busy,sizeof(busy)-1);
            }
          }
          used=0; invalid=false;
        }
        else if(c>=32 && c<=126 && used<sizeof(line)-1 && !invalid) line[used++]=c;
        else invalid=true;
      }
    } break;
    case ESP_TYPE_FILE_FIRST: mks_wifi_start_file_upload(packet); break;
    case ESP_TYPE_WIFI_LIST: scan_report(p,n); break;
    default: break;
  }
}

bool sergey_wifi_dispatch() {
  if (!queue.ring_buffer.occupied() || queue.ring_buffer.command_port().index != 1 || parser.command_letter != 'M'
      || !multiSerial.portMask.enabled(SERIAL_PORTMASK(1)) || multiSerial.portMask.enabled(SERIAL_PORTMASK(0))) return false;
  switch (parser.codenum) {
    case 23: {
      if (marlin.printingIsActive() || marlin.printingIsPaused() || planner.has_blocks_queued() || !parser.string_arg) { SERIAL_ECHO_MSG("WiFi: printer busy or missing filename"); return true; }
      char short_name[14];
      if (sergey_wifi_lookup(parser.string_arg,short_name,sizeof(short_name))) {
        char absolute[15]; snprintf(absolute,sizeof(absolute),"/%s",short_name); card.openFileRead(absolute);
      }
      else SERIAL_ECHO_MSG("WiFi: file not found");
      return true;
    }
    case 30:
      if (!marlin.printingIsActive() && !marlin.printingIsPaused() && !card.isFileOpen() && !planner.has_blocks_queued() && parser.string_arg)
        sergey_wifi_delete(parser.string_arg);
      else SERIAL_ECHO_MSG("WiFi: printer busy");
      return true;
    case 997:
      sergey_wifi_report_state(true); return true;
    case 991:
      SERIAL_ECHOLNPGM("T:",thermalManager.degHotend(0)," /",thermalManager.degTargetHotend(0)," B:",thermalManager.degBed()," /",thermalManager.degTargetBed()," T0:",thermalManager.degHotend(0)," /",thermalManager.degTargetHotend(0)," T1:0 /0 @:0 B@:0"); return true;
    case 992: {
      const uint32_t s=print_job_timer.duration(); char b[32];
      snprintf(b,sizeof(b),"M992 %02lu:%02lu:%02lu",(unsigned long)(s/3600),(unsigned long)((s/60)%60),(unsigned long)(s%60)); SERIAL_ECHOLN(b); return true;
    }
    case 994:
      SERIAL_ECHOLNPGM("M994 ",card.longFilename[0]?card.longFilename:card.filename,";",card.getFileSize()); return true;
    case 115: SERIAL_ECHOLNPGM("FIRMWARE_NAME:TFT24"); return true;
    default: return false;
  }
}
#endif
