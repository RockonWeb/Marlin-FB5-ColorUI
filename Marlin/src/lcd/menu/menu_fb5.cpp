// Ghost 5 / Marlin Color UI: MKS WiFi manager and quick actions.
#include "../../inc/MarlinConfigPre.h"
#if ALL(HAS_MARLINUI_MENU, TFT_COLOR_UI, TOUCH_SCREEN, SERGEY_MKS_WIFI) && DISABLED(NOVIN3DP_GALAXY_UI)

#include "menu_item.h"
#include "../tft/ui_common.h"
#include "../tft/touch.h"
#include "../../module/mks_wifi/sergey_port.h"
#include "../../gcode/queue.h"
#include "../../module/temperature.h"
#include "../../module/planner.h"
#include "../../sd/cardreader.h"
#include "../../MarlinCore.h"

static_assert(MAX_CONTROLS >= 43, "FB5 keyboard requires 43 touch controls");

extern char wifi_firm_ver[20];
void menu_motion();
void menu_temperature();
#if ANY(HAS_LEVELING, HAS_BED_PROBE, ASSISTED_TRAMMING_WIZARD, LCD_BED_TRAMMING)
  void menu_probe_level();
#endif

namespace {
  mks_wifi_settings_t draft;
  char edit_buf[64];
  enum EditTarget : uint8_t { SSID, PASSWORD, COMMAND };
  EditTarget target;
  uint8_t page, limit;
  bool reveal;
  enum Key : int32_t { PAGE = 256, SPACE, DEL, CLEAR, SHOW, OK, CANCEL_KEY };

  void wifi_menu();
  void keyboard();
  void scan_menu();
  void quick_menu();

  bool idle_for_change() {
    return !marlin.printingIsActive() && !marlin.printingIsPaused()
      && !card.isFileOpen() && !planner.has_blocks_queued()
      && wifi_link_state != WIFI_TRANS_FILE && wifi_link_state != WIFI_WAIT_TRANS_START;
  }

  void report_status(FSTR_P msg) {
    ui.set_status(msg);
    ui.return_to_status();
  }

  void erase_editor() {
    memset(edit_buf, 0, sizeof(edit_buf));
    reveal = false;
  }

  void close_keyboard() {
    erase_editor();
    ui.defer_status_screen(false);
    ui.goto_previous_screen();
  }

  void key_event(touch_event_t *event) {
    ui.chirp();
    const int32_t key = event->index;
    const size_t len = strlen(edit_buf);
    switch (key) {
      case PAGE: page = (page + 1) % 3; break;
      case DEL:
        if (len) {
          size_t pos = len - 1;
          while (pos && (uint8_t(edit_buf[pos]) & 0xC0) == 0x80) --pos;
          edit_buf[pos] = 0;
        }
        break;
      case CLEAR: memset(edit_buf, 0, sizeof(edit_buf)); break;
      case SHOW: reveal = !reveal; break;
      case CANCEL_KEY: close_keyboard(); return;
      case OK:
        if (target == COMMAND) {
          if (!idle_for_change()) { close_keyboard(); report_status(F("Printer busy")); return; }
          if (len && !queue.enqueue_one(edit_buf)) { ERR_BUZZ(); return; }
          erase_editor();
          ui.defer_status_screen(false);
          report_status(F("G-code queued"));
          return;
        }
        if (target == SSID) {
          if (strcmp((const char*)draft.ssid, edit_buf)) memset(draft.key, 0, sizeof(draft.key));
          strlcpy((char*)draft.ssid, edit_buf, sizeof(draft.ssid));
        }
        else strlcpy((char*)draft.key, edit_buf, sizeof(draft.key));
        close_keyboard();
        return;
      default:
        if (len < limit && (key == SPACE || (key >= 32 && key <= 126))) {
          edit_buf[len] = key == SPACE ? ' ' : char(key);
          edit_buf[len + 1] = 0;
        }
        break;
    }
    ui.refresh();
  }

  void key_button(const char *label, uint16_t x, uint16_t y, uint16_t w, uint16_t h, int32_t code) {
    tft.drawSimpleBtn(label, x, y, w, h, COLOR_DARKGREY, COLOR_WHITE, BTN_FILLED, false,
                      CALLBACK, intptr_t(key_event), code);
  }

  // 36-keys per page, seven actions. Touch::MAX_CONTROLS must be >= 43.
  void keyboard() {
    ui.defer_status_screen();
    if (!ui.should_draw()) return;
    ui.clear_for_drawing();
    touch.enable();
    const char *title = target == SSID ? "WiFi SSID" : target == PASSWORD ? "WiFi password" : "G-code command";
    tft.canvas(0, 0, TFT_WIDTH, 33);
    tft.set_background(COLOR_BACKGROUND);
    tft_string.set(title);
    tft.add_text(tft_string.center(TFT_WIDTH), tft_string.vcenter(33), COLOR_WHITE, tft_string);
    char shown[64];
    const size_t n = strlen(edit_buf);
    if (target == PASSWORD && !reveal) { memset(shown, '*', n); shown[n] = 0; }
    else strlcpy(shown, edit_buf, sizeof(shown));
    // Draw the suffix that fits, not the entire 63-character password.
    const char *visible = shown;
    do { tft_string.set(visible); if (tft_string.width() <= TFT_WIDTH - 16 || !*visible) break; do { ++visible; } while ((uint8_t(*visible) & 0xC0) == 0x80); } while (true);
    tft.canvas(4, 34, TFT_WIDTH - 8, 40);
    tft.set_background(COLOR_DARKGREY);
    tft.add_text(4, tft_string.vcenter(40), COLOR_WHITE, tft_string);
    tft.queue.sync();
    // Clear text is not retained in the display queue after sync.
    memset(shown, 0, sizeof(shown));

    static const char lower[] = "1234567890qwertyuiopasdfghjklzxcvbnm";
    static const char upper[] = "1234567890QWERTYUIOPASDFGHJKLZXCVBNM";
    static const char symbols[] = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
    const char *keys = page == 0 ? lower : page == 1 ? upper : symbols;
    const uint16_t kw = TFT_WIDTH / 10, kh = (TFT_HEIGHT - 78) / 5;
    for (uint8_t i = 0; keys[i]; ++i) {
      const char label[] = { keys[i], '\0' };
      key_button(label, (i % 10) * kw + 2, 76 + (i / 10) * kh, kw - 4, kh - 3, uint8_t(keys[i]));
      if (i % 10 == 9) tft.queue.sync();
    }
    tft.queue.sync();
    const uint16_t bw = TFT_WIDTH / 7, y = 76 + 4 * kh;
    const char *labels[] = { page == 0 ? "ABC" : page == 1 ? "!#?" : "abc", "Space", "Del", "Clr", reveal ? "Hide" : "Show", "OK", "Back" };
    const int32_t codes[] = { PAGE, SPACE, DEL, CLEAR, SHOW, OK, CANCEL_KEY };
    for (uint8_t i = 0; i < 7; ++i) {
      if (i == 4 && target != PASSWORD) continue;
      key_button(labels[i], i * bw + 2, y, bw - 4, kh - 3, codes[i]);
    }
    tft.queue.sync();
  }

  void begin_editor(EditTarget which) {
    target = which;
    page = 0;
    erase_editor();
    if (which == SSID) {
      limit = sizeof(draft.ssid) - 1;
      strlcpy(edit_buf, (const char*)draft.ssid, sizeof(edit_buf));
    }
    else if (which == PASSWORD) {
      limit = sizeof(draft.key) - 1;
      strlcpy(edit_buf, (const char*)draft.key, sizeof(edit_buf));
    }
    else limit = MAX_CMD_SIZE < sizeof(edit_buf) ? MAX_CMD_SIZE - 1 : sizeof(edit_buf) - 1;
    ui.goto_screen(keyboard);
  }

  void apply_wifi() {
    if (!idle_for_change()) { report_status(F("Printer busy")); return; }
    if (!draft.ssid[0]) { report_status(F("Enter WiFi SSID first")); return; }
    const size_t n = strlen((const char*)draft.key);
    if (n && n < 8) { report_status(F("WiFi password: 8+ chars")); return; }
    mks_wifi = draft;
    mks_wifi_apply_settings();
    #if ENABLED(EEPROM_SETTINGS)
      ui.store_settings();
    #endif
    report_status(F("WiFi settings sent"));
  }

  void reconnect() {
    if (!idle_for_change()) { report_status(F("Printer busy")); return; }
    sergey_wifi_reconnect();
    report_status(F("WiFi module restarted"));
  }

  const char *link_text() {
    switch (wifi_link_state) {
      case WIFI_CONNECTED: return "Connected";
      case WIFI_TRANS_FILE: case WIFI_WAIT_TRANS_START: return "Transferring";
      case WIFI_EXCEPTION: return "Error";
      case WIFI_NOT_CONFIG: return "Not configured";
      default: return "Connecting";
    }
  }

  void request_scan() {
    if (!idle_for_change()) { report_status(F("Printer busy")); return; }
    wifi_list.getNameNum = 0;
    get_wifi_list_command_send();
    ui.refresh();
  }

  void enter_scan() {
    if (!idle_for_change()) { report_status(F("Printer busy")); return; }
    request_scan();
    ui.goto_screen(scan_menu);
  }

  void choose_network() {
    const int i = MenuItemBase::itemIndex;
    if (i < 0 || i >= wifi_list.getNameNum || i >= WIFI_TOTAL_NUMBER) return;
    const char *ssid = (const char*)wifi_list.wifiName[i];
    if (!*ssid || strlen(ssid) >= sizeof(draft.ssid)) return;
    if (strcmp((const char*)draft.ssid, ssid)) memset(draft.key, 0, sizeof(draft.key));
    strlcpy((char*)draft.ssid, ssid, sizeof(draft.ssid));
    draft.mode = STA_MODEL;
    ui.goto_previous_screen();
  }

  void scan_menu() {
    static int8_t old_count = -1;
    const int8_t count = wifi_list.getNameNum < 0 ? 0 : wifi_list.getNameNum > WIFI_TOTAL_NUMBER ? WIFI_TOTAL_NUMBER : wifi_list.getNameNum;
    if (count != old_count) { old_count = count; ui.refresh(); }
    START_MENU();
    BACK_ITEM_F(F("WiFi"));
    ACTION_ITEM_F(F("Scan again"), request_scan);
    if (!count) STATIC_ITEM_F(F("Waiting / no networks"), SS_CENTER);
    for (int8_t i = 0; i < count; ++i) {
      const char *ssid = (const char*)wifi_list.wifiName[i];
      if (*ssid) ACTION_ITEM_N_S_F(i, ssid, F("$"), choose_network);
    }
    END_MENU();
  }

  void queue_update() {
    if (!idle_for_change()) { report_status(F("Printer busy")); return; }
    ui.return_to_status();
    sergey_wifi_install_staged();
  }

  void wifi_menu() {
    START_MENU();
    BACK_ITEM(MSG_MAIN_MENU);
    STATIC_ITEM_F(F("Link: "), SS_LEFT, link_text());
    STATIC_ITEM_F(F("IP: "), SS_LEFT, wifi_link_state == WIFI_CONNECTED ? ipPara.ip_addr : "--");
    STATIC_ITEM_F(F("ESP: "), SS_LEFT, wifi_firm_ver[0] ? wifi_firm_ver : "--");
    if (wifi_list.wifiConnectedName[0]) STATIC_ITEM_F(F("Network: "), SS_LEFT, (const char*)wifi_list.wifiConnectedName);
    STATIC_ITEM_F(F("SSID: "), SS_LEFT, draft.ssid[0] ? (const char*)draft.ssid : "--");
    STATIC_ITEM_F(F("Password: "), SS_LEFT, draft.key[0] ? "Set" : "Empty");
    STATIC_ITEM_F(F("Mode: "), SS_LEFT, draft.mode == AP_MODEL ? "Access point" : "Client");
    ACTION_ITEM_F(F("Refresh status"), []{ ui.refresh(); });
    ACTION_ITEM_F(F("Switch client / AP"), []{ draft.mode = draft.mode == AP_MODEL ? STA_MODEL : AP_MODEL; ui.refresh(); });
    SUBMENU_F(F("Scan networks"), enter_scan);
    SUBMENU_F(F("Edit SSID"), []{ begin_editor(SSID); });
    SUBMENU_F(F("Edit password"), []{ begin_editor(PASSWORD); });
    ACTION_ITEM_F(F("Apply and save"), apply_wifi);
    ACTION_ITEM_F(F("Reconnect"), reconnect);
    YESNO_ITEM_F(F("Install uploaded Marlin"), queue_update, nullptr, F("Install staged firmware and restart?"));
    END_MENU();
  }

  void quick_menu() {
    const bool safe = idle_for_change();
    START_MENU();
    BACK_ITEM(MSG_MAIN_MENU);
    if (safe) {
      ACTION_ITEM_F(F("Home all axes"), []{ if (idle_for_change()) queue.inject(F("G28")); });
      SUBMENU_F(F("Move axes"), ui.move_axis_screen);
      #if ANY(HAS_LEVELING, HAS_BED_PROBE, ASSISTED_TRAMMING_WIZARD, LCD_BED_TRAMMING)
        SUBMENU_F(F("Bed leveling / mesh"), menu_probe_level);
      #endif
      SUBMENU_F(F("Motion settings"), menu_motion);
      YESNO_ITEM_F(F("Disable motors"), []{ if (idle_for_change()) queue.inject(F("M84")); }, nullptr, F("Disable motors?"));
    }
    SUBMENU_F(F("Temperature / fan"), menu_temperature);
    ACTION_ITEM_F(F("Cooldown"), []{ if (idle_for_change()) queue.inject(F("M104 S0\nM140 S0\nM107")); });
    ACTION_ITEM_F(F("Speed / flow 100%"), []{ queue.inject(F("M220 S100\nM221 S100")); });
    #if ENABLED(EEPROM_SETTINGS)
      ACTION_ITEM_F(F("Save settings"), ui.store_settings);
    #endif
    if (safe) SUBMENU_F(F("G-code command"), []{ begin_editor(COMMAND); });
    END_MENU();
  }
}

void menu_fb5_sound() {
  START_MENU();
  BACK_ITEM(MSG_MAIN_MENU);
    EDIT_ITEM_F(bool, F("Button feedback"), &fb5_sounds[FB5_SOUND_TOUCH]);
    EDIT_ITEM_F(bool, F("Menu / leveling OK"), &fb5_sounds[FB5_SOUND_UI_OK]);
    EDIT_ITEM_F(bool, F("Menu error"), &fb5_sounds[FB5_SOUND_UI_ERROR]);
    EDIT_ITEM_F(bool, F("WiFi upload start"), &fb5_sounds[FB5_SOUND_UPLOAD_START]);
    EDIT_ITEM_F(bool, F("WiFi upload success"), &fb5_sounds[FB5_SOUND_UPLOAD_OK]);
    EDIT_ITEM_F(bool, F("WiFi upload failure"), &fb5_sounds[FB5_SOUND_UPLOAD_ERROR]);
    EDIT_ITEM_F(bool, F("Print finished"), &fb5_sounds[FB5_SOUND_PRINT_DONE]);
    EDIT_ITEM_F(bool, F("Power on"), &fb5_sounds[FB5_SOUND_STARTUP]);
    EDIT_ITEM_F(bool, F("M300 G-code tones"), &fb5_sounds[FB5_SOUND_GCODE]);
  #if ENABLED(EEPROM_SETTINGS)
    if (!marlin.printingIsActive() && !marlin.printingIsPaused())
      ACTION_ITEM_F(F("Save sound settings"), ui.store_settings);
  #endif
  ACTION_ITEM_F(F("Reset sound defaults"), []{ fb5_sound_reset(); ui.refresh(); });
  END_MENU();
}

void menu_fb5_wifi() { draft = mks_wifi; ui.goto_screen(wifi_menu); }
void menu_fb5_quick() { ui.goto_screen(quick_menu); }

#endif
