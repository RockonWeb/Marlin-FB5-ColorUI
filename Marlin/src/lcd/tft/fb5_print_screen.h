/**
 * FB5 480x320 print dashboard for Marlin Color UI.
 * QOI pixel decoding adapted from Marlin's qoi_decoder.cpp and gx_thumb.cpp.
 * GPL-3.0-or-later, same license as Marlin.
 * Included only by ui_color_ui.cpp, after its existing includes.
 */
#pragma once

namespace fb5_print {
  constexpr uint16_t thumb_x = 8, thumb_y = 36, thumb_w = 200, thumb_h = 200;
  constexpr uint32_t scan_limit = 256UL * 1024;
  constexpr uint32_t max_encoded = 270000UL;
  static_assert(TFT_BUFFER_WORDS >= thumb_w, "FB5 print thumbnail requires a 200-word TFT buffer");
  enum Stage : uint8_t { DORMANT, SCAN, DECODE, DONE, MISSING };
  static struct {
    MediaFile file;
    Stage stage;
    uint32_t epoch, offset, data_pos, data_len, b64_left, bits;
    uint16_t width, height, row;
    uint8_t buf[256];
    uint16_t pos, len;
    char line[96];
    uint8_t line_len, nbits, index[64][4], px[4], run;
    bool drawn;
    millis_t next_ms;
  } T;
  // SdFile is a value-type handle, without a heap allocation or OS resource.
  // Drop the read-only snapshot without sync() on a potentially removed card.
  static const MediaFile empty_file;
  static bool was_active;

  static bool active() {
    return card.isFileOpen() && (card.isStillPrinting() || print_job_timer.isPaused()
      || (card.isPaused() && print_job_timer.isRunning()));
  }

  static void forget() {
    T.file = empty_file;
    T.stage = DORMANT;
    T.drawn = false;
  }

  static void area_text(const uint16_t x, const uint16_t y, const uint16_t w, const uint16_t h,
                        const char *s, const uint16_t color = COLOR_MENU_TEXT) {
    tft.canvas(x, y, w, h);
    tft.set_background(COLOR_BACKGROUND);
    tft_string.set(s);
    tft.add_text(3, tft_string.vcenter(h), color, tft_string, w - 6);
  }

  static void placeholder(const char *s) {
    tft.canvas(thumb_x, thumb_y, thumb_w, thumb_h);
    tft.set_background(COLOR_BACKGROUND);
    tft.add_rectangle(0, 0, thumb_w, thumb_h, COLOR_PROGRESS_FRAME);
    tft_string.set(s);
    tft.add_text(tft_string.center(thumb_w), tft_string.vcenter(thumb_h), COLOR_MENU_TEXT, tft_string);
  }

  static void fail() {
    T.file = empty_file;
    T.stage = MISSING;
    placeholder("No QOI preview");
  }

  static int16_t raw_byte() {
    if (T.pos >= T.len) {
      const int16_t n = T.file.read(T.buf, sizeof(T.buf));
      if (n <= 0) return -1;
      T.pos = 0; T.len = uint16_t(n);
    }
    ++T.offset;
    return T.buf[T.pos++];
  }

  static int16_t data_byte() {
    uint16_t skipped = 0;
    while (T.nbits < 8) {
      if (!T.b64_left || T.offset >= T.data_pos + 2 * T.data_len + 1024 || ++skipped > 256) return -1;
      const int16_t c = raw_byte();
      if (c < 0) return -1;
      int8_t v;
      if (WITHIN(c, 'A', 'Z')) v = c - 'A';
      else if (WITHIN(c, 'a', 'z')) v = c - 'a' + 26;
      else if (WITHIN(c, '0', '9')) v = c - '0' + 52;
      else if (c == '+') v = 62;
      else if (c == '/') v = 63;
      else if (c == ';' || c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
      else return -1;
      --T.b64_left;
      T.bits = (T.bits << 6) | uint8_t(v);
      T.nbits += 6;
    }
    T.nbits -= 8;
    return (T.bits >> T.nbits) & 0xFF;
  }

  static uint32_t be32(const uint8_t *p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
  }

  static void begin_decode() {
    if (!T.data_len || !T.file.seekSet(T.data_pos)) { fail(); return; }
    T.offset = T.data_pos; T.pos = T.len = 0;
    T.b64_left = T.data_len; T.bits = 0; T.nbits = 0;
    uint8_t hdr[14];
    for (uint8_t i = 0; i < sizeof(hdr); ++i) {
      const int16_t b = data_byte();
      if (b < 0) { fail(); return; }
      hdr[i] = b;
    }
    if (memcmp(hdr, "qoif", 4) || be32(hdr + 4) != T.width || be32(hdr + 8) != T.height
        || (hdr[12] != 3 && hdr[12] != 4) || hdr[13] > 1) { fail(); return; }
    memset(T.index, 0, sizeof(T.index));
    memset(T.px, 0, sizeof(T.px)); T.px[3] = 255;
    T.run = 0; T.row = 0;
    T.stage = DECODE;
    // Clear the loading message once, never overpaint the decoded rows.
    tft.fill(thumb_x, thumb_y, thumb_w, thumb_h, COLOR_BACKGROUND);
  }

  static void scan_line() {
    T.line[T.line_len] = 0;
    const char *p = T.line;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p && *p != ';') { begin_decode(); return; }
    const char *tag = strstr(p, "thumbnail_QOI begin ");
    if (tag) {
      char *end;
      const unsigned long w = strtoul(tag + 20, &end, 10);
      if (*end == 'x') {
        const unsigned long h = strtoul(end + 1, &end, 10);
        const unsigned long n = strtoul(end, nullptr, 10);
        if (w && w <= thumb_w && h && h <= thumb_h && n && n <= max_encoded
            && w * h > uint32_t(T.width) * T.height) {
          T.width = w; T.height = h; T.data_pos = T.offset; T.data_len = n;
          if (w == thumb_w && h == thumb_h) begin_decode();
        }
      }
    }
    T.line_len = 0;
  }

  static bool qoi_pixel() {
    if (T.run) { --T.run; return true; }
    const int16_t b1 = data_byte();
    if (b1 < 0) return false;
    if (b1 == 0xFE || b1 == 0xFF) {
      for (uint8_t i = 0; i < (b1 == 0xFE ? 3 : 4); ++i) {
        const int16_t b = data_byte();
        if (b < 0) return false;
        T.px[i] = uint8_t(b);
      }
    }
    else switch (b1 >> 6) {
      case 0: memcpy(T.px, T.index[b1], 4); break;
      case 1:
        T.px[0] += ((b1 >> 4) & 3) - 2;
        T.px[1] += ((b1 >> 2) & 3) - 2;
        T.px[2] += (b1 & 3) - 2;
        break;
      case 2: {
        const int16_t b2 = data_byte();
        if (b2 < 0) return false;
        const int8_t vg = (b1 & 0x3F) - 32;
        T.px[0] += vg - 8 + ((b2 >> 4) & 15);
        T.px[1] += vg;
        T.px[2] += vg - 8 + (b2 & 15);
      } break;
      case 3: T.run = b1 & 0x3F; break;
    }
    memcpy(T.index[(T.px[0] * 3 + T.px[1] * 5 + T.px[2] * 7 + T.px[3] * 11) & 63], T.px, 4);
    return true;
  }

  static void start() {
    forget();
    T.epoch = card.fb5_preview_epoch;
    T.drawn = true;
    T.offset = T.data_pos = T.data_len = 0;
    T.width = T.height = 0; T.line_len = 0;
    T.pos = T.len = 0;
    T.next_ms = millis();
    if (!card.fb5_preview_snapshot(T.file)) { fail(); return; }
    T.stage = SCAN;
    placeholder("Loading preview");
  }

  // At most 512 bytes of header scanning or one 200-pixel row per idle slice.
  // No card.get(), setIndex(), openFileRead(), idle(), or nested ui.update().
  static void step() {
    if (!ui.on_status_screen() || !active() || !T.drawn || T.epoch != card.fb5_preview_epoch) return;
    if (T.stage != SCAN && T.stage != DECODE) return;
    if (!tft.queue.is_empty() || tft.is_busy()) return;
    const uint8_t queued = planner.movesplanned();
    if (queued && queued < 4) return; // Give an almost-empty motion queue priority
    const millis_t now = millis();
    if (PENDING(now, T.next_ms)) return;
    T.next_ms = now + 5;
    if (T.stage == SCAN) {
      for (uint16_t i = 0; i < 512 && T.stage == SCAN; ++i) {
        if (T.offset >= scan_limit) { begin_decode(); break; }
        const int16_t c = raw_byte();
        if (c < 0) { begin_decode(); break; }
        if (c == '\n') scan_line();
        else if (c != '\r' && T.line_len < sizeof(T.line) - 1) T.line[T.line_len++] = char(c);
      }
      return;
    }
    for (uint16_t col = 0; col < T.width; ++col) {
      if (!qoi_pixel()) { fail(); return; }
      const uint16_t rgb = T.px[3] < 128 ? COLOR_BACKGROUND
        : uint16_t((T.px[0] & 0xF8) << 8 | (T.px[1] & 0xFC) << 3 | T.px[2] >> 3);
      tft.buffer[col] = ENDIAN_COLOR(rgb);
    }
    const uint16_t x = thumb_x + (thumb_w - T.width) / 2, y = thumb_y + (thumb_h - T.height) / 2 + T.row;
    tft.set_window(x, y, x + T.width - 1, y);
    tft.write_sequence(tft.buffer, T.width);
    if (++T.row == T.height) { T.file = empty_file; T.stage = DONE; }
  }

  static void pause_resume(touch_event_t*) {
    if (!active()) return;
    if (card.isPaused()) ui.resume_print();
    else if (card.isStillPrinting()) ui.pause_print();
  }

  static void tune(touch_event_t*) { if (active()) { ui.push_current_screen(); ui.goto_screen(menu_tune); } }

  static void metric(const uint16_t y, const char *label, const char *value, const uint16_t color = COLOR_MENU_VALUE) {
    tft.canvas(220, y, 256, 27);
    tft.set_background(COLOR_BACKGROUND);
    tft_string.set(label);
    tft.add_text(4, tft_string.vcenter(27), COLOR_MENU_TEXT, tft_string, 112);
    tft_string.set(value);
    tft.add_text(116, tft_string.vcenter(27), color, tft_string, 136);
  }

  static void format_time(char *out, const uint32_t seconds) {
    snprintf(out, 40, "%lu:%02u:%02u", (unsigned long)(seconds / 3600),
             unsigned(seconds / 60 % 60), unsigned(seconds % 60));
  }

  static void draw() {
    if (!T.drawn || T.epoch != card.fb5_preview_epoch) start();
    touch.clear();
    area_text(4, 0, 344, 32, card.fb5_preview_name, COLOR_WHITE);
    area_text(350, 0, 130, 32, card.isPaused() ? "PAUSED" : "PRINTING", COLOR_MENU_VALUE);
    char value[40];
    snprintf(value, sizeof(value), "%d / %d C", int(thermalManager.wholeDegHotend(0)), int(thermalManager.degTargetHotend(0)));
    metric(36, "Nozzle", value, COLOR_HOTEND);
    touch.add_control(HEATER, 220, 36, 256, 27, H_E0);
    snprintf(value, sizeof(value), "%d / %d C", int(thermalManager.wholeDegBed()), int(thermalManager.degTargetBed()));
    metric(63, "Bed", value, COLOR_HEATED_BED);
    touch.add_control(HEATER, 220, 63, 256, 27, H_BED);
    snprintf(value, sizeof(value), "%u%%", unsigned((uint16_t(fans[0].speed) * 100 + 127) / 255));
    metric(90, "Fan", value);
    touch.add_control(FAN, 220, 90, 256, 27);
    snprintf(value, sizeof(value), "%d%%", int(motion.feedrate_percentage));
    metric(117, "Speed", value);
    touch.add_control(FEEDRATE, 220, 117, 256, 27);
    snprintf(value, sizeof(value), "%d%%", int(planner.flow_percentage[motion.extruder]));
    metric(144, "Flow", value);
    touch.add_control(FLOWRATE, 220, 144, 256, 27, motion.extruder);
    metric(171, "Z (mm)", motion.axis_should_home(Z_AXIS) ? "?" : ftostr52sp(motion.logical_z(motion.position.z)));
    format_time(value, print_job_timer.duration());
    metric(198, "Elapsed", value);
    const uint8_t percent = _MIN(ui.get_progress_percent(), 100);
    uint32_t remaining = 0;
    #if ANY(SHOW_REMAINING_TIME, SET_PROGRESS_MANUALLY)
      remaining = ui.get_remaining_time();
    #else
      if (percent > 0 && percent < 100) remaining = uint32_t(uint64_t(print_job_timer.duration()) * (100 - percent) / percent);
    #endif
    if (percent == 100) strcpy(value, "0:00:00");
    else if (remaining) format_time(value, remaining);
    else strcpy(value, "--:--:--");
    metric(225, "Left (est.)", value);
    tft.canvas(8, 242, 200, 12);
    tft.set_background(COLOR_PROGRESS_BG);
    tft.add_rectangle(0, 0, 200, 12, COLOR_PROGRESS_FRAME);
    if (percent) tft.add_bar(1, 1, 198 * percent / 100, 10, COLOR_PROGRESS_BAR);
    snprintf(value, sizeof(value), "%u%%", unsigned(percent));
    area_text(8, 255, 88, 25, value, COLOR_MENU_VALUE);
    area_text(96, 255, 380, 25, ui.status_message, COLOR_STATUS_MESSAGE);
    tft.drawSimpleBtn(card.isPaused() ? "Resume" : "Pause", 4, 282, 116, 36, COLOR_CONTROL_ENABLED, COLOR_BLACK, BTN_FILLED, false, CALLBACK, intptr_t(pause_resume));
    tft.drawSimpleBtn("Stop", 124, 282, 116, 36, COLOR_CONTROL_CANCEL, COLOR_WHITE, BTN_FILLED, false, STOP);
    tft.drawSimpleBtn("Tune", 244, 282, 116, 36, COLOR_CONTROL_ENABLED, COLOR_BLACK, BTN_FILLED, false, CALLBACK, intptr_t(tune));
    tft.drawSimpleBtn("Menu", 364, 282, 112, 36, COLOR_CONTROL_ENABLED, COLOR_BLACK, BTN_FILLED, false, MENU_SCREEN, intptr_t(menu_main));
  }
}

void fb5_print_screen_invalidate() { fb5_print::forget(); }
