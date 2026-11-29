/** FB5 480x320 Color UI thumbnail gallery. GPL-3.0-or-later.
 * QOI decoder adapted from the FB5 print dashboard / Marlin QOI decoder.
 * No full-frame image cache; one reader and one output row at a time.
 */
#pragma once

void fb5_gallery_confirm(); // native SD selection/confirmation, menu_media.cpp
void menu_file_selector();
namespace fb5_gallery {
  constexpr uint8_t slots = 6;
  constexpr uint16_t tile_w = 156, tile_h = 125, tile_thumb = 96;
  constexpr uint32_t scan_limit = 256UL * 1024, max_encoded = 270000UL;
  static_assert(TFT_BUFFER_WORDS >= tile_thumb, "FB5 gallery TFT buffer too small");
  enum Stage : uint8_t { DORMANT, SCAN, DECODE, DONE, MISSING };
  static struct {
    MediaFile file;
    Stage stage;
    uint32_t offset, data_pos, data_len, b64_left, bits;
    uint16_t width, height, row, outw, outh, outrow;
    uint8_t buf[256];
    uint16_t pos, len;
    char line[96];
    uint8_t line_len, nbits, index[64][4], px[4], run;
  } T;
  static const MediaFile empty_file;
  static struct Tile {
    char sfn[FILENAME_LENGTH], name[LONG_FILENAME_BYTES];
    bool dir, valid;
    uint16_t scroll;
    uint8_t hold;
  } tiles[slots];
  static uint16_t page;
  static int16_t count;
  static uint32_t revision = UINT32_MAX;
  static bool ready, dirty = true;
  static uint8_t tile, scroll_slot;
  static millis_t next_scroll, next_step;

  static uint16_t x(const uint8_t i) { return 4 + (i % 3) * 160; }
  static uint16_t y(const uint8_t i) { return 27 + (i / 3) * 127; }
  static uint16_t tx() { return x(tile) + (tile_w - tile_thumb) / 2; }
  static uint16_t ty() { return y(tile) + 2; }
  static bool current() { return ui.currentScreen == menu_file_selector; }
  static bool idle_media() { return card.isMounted() && !card.isFileOpen() && !marlin.printingIsActive() && !marlin.printingIsPaused(); }
  static void stop_reader() { T.file = empty_file; T.stage = DORMANT; }
  static void invalidate() { stop_reader(); ready = false; dirty = true; }
  static void clear_thumb() { tft.fill(x(tile) + 2, ty(), tile_w - 4, tile_thumb, COLOR_BACKGROUND); }
  static void placeholder(const char *label) {
    tft.canvas(x(tile) + 2, ty(), tile_w - 4, tile_thumb);
    tft.set_background(COLOR_BACKGROUND);
    tft_string.set(label);
    tft.add_text(tft_string.center(tile_w - 4), tft_string.vcenter(tile_thumb), COLOR_MENU_TEXT, tft_string, tile_w - 8);
  }
  static void fail() { T.file = empty_file; T.stage = MISSING; placeholder("No preview"); }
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
    const uint16_t largest = _MAX(T.width, T.height);
    T.outw = _MAX(1, uint32_t(T.width) * _MIN(largest, tile_thumb) / largest);
    T.outh = _MAX(1, uint32_t(T.height) * _MIN(largest, tile_thumb) / largest);
    T.outrow = 0;
    clear_thumb();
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
        if (w && w <= 200 && h && h <= 200 && n && n <= max_encoded) {
          T.width = w; T.height = h; T.data_pos = T.offset; T.data_len = n;
          begin_decode();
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


  // Keep UTF-8 offsets on character boundaries. The current FB5 uses ASCII filenames.
  static uint16_t next_char(const char *s, uint16_t p) {
    if (s[p]) { ++p; while ((uint8_t(s[p]) & 0xC0) == 0x80) ++p; }
    return p;
  }
  static void name(const uint8_t i, const bool advance=false) {
    Tile &v = tiles[i];
    if (!v.valid) return;
    tft_string.set(v.name);
    if (advance) {
      if (tft_string.width() <= tile_w - 8) return;
      if (v.hold) { --v.hold; return; }
      tft_string.set(v.name + v.scroll);
      if (tft_string.width() <= tile_w - 8) { v.scroll = 0; v.hold = 2; }
      else v.scroll = next_char(v.name, v.scroll);
    }
    tft.canvas(x(i) + 2, y(i) + 98, tile_w - 4, 26);
    tft.set_background(COLOR_BACKGROUND);
    tft_string.set(v.name + v.scroll);
    tft.add_text(2, tft_string.vcenter(26), COLOR_MENU_TEXT, tft_string, tile_w - 8);
  }
  static void select(const int16_t n) {
    #if ENABLED(SERGEY_MKS_WIFI)
      card.fb5_select_menu_file(n);
    #else
      card.selectFileByIndexSorted(n);
    #endif
  }
  static void page_change(const uint16_t p) {
    page = p; invalidate(); touch.clear();
  }
  static void click_tile(touch_event_t *e) {
    if (!current() || !ready || !idle_media() || revision != card.fb5_gallery_revision) return;
    const int32_t i = e->index;
    if (i < 0 || i >= slots || !tiles[i].valid) return;
    const int32_t index = uint32_t(page) * slots + i;
    if (index >= card.get_num_items()) { invalidate(); return; }
    select(index);
    if (strcasecmp(card.filename, tiles[i].sfn) || card.flag.filenameIsDir != tiles[i].dir) { invalidate(); return; }
    stop_reader();
    if (tiles[i].dir) {
      card.cd(card.filename);
      page_change(0);
    }
    else fb5_gallery_confirm();
  }
  static void back(touch_event_t*) { stop_reader(); ui.goto_previous_screen(); }
  static void up(touch_event_t*) { if (idle_media() && !card.flag.workDirIsRoot) { card.cdup(); page_change(0); } }
  static void prev(touch_event_t*) { if (page) page_change(page - 1); }
  static void next(touch_event_t*) { if (uint32_t(page + 1) * slots < uint16_t(count)) page_change(page + 1); }
  static void refresh(touch_event_t*) {
    if (card.isFileOpen() || marlin.printingIsActive() || marlin.printingIsPaused()) return;
    stop_reader(); card.mount(); page_change(0);
  }
  static void button(const char *s, const uint16_t px, const uint16_t w, touch_handler_t cb) {
    tft.drawSimpleBtn(s, px, 281, w, 36, COLOR_CONTROL_ENABLED, COLOR_BLACK, BTN_FILLED, false, CALLBACK, intptr_t(cb));
  }
  static void header() {
    char title[40];
    const unsigned pages = count > 0 ? (uint16_t(count) + slots - 1) / slots : 1;
    snprintf(title, sizeof(title), "Print files   %u/%u", unsigned(page + 1), pages);
    tft.canvas(0, 0, TFT_WIDTH, 26);
    tft.set_background(COLOR_BACKGROUND);
    tft_string.set(title);
    tft.add_text(6, tft_string.vcenter(26), COLOR_MENU_TEXT, tft_string);
    button("Back", 4, 76, back);
    if (!card.flag.workDirIsRoot && idle_media()) button("Up", 84, 76, up);
    if (page) button("Prev", 164, 96, prev);
    if (uint32_t(page + 1) * slots < uint16_t(count)) button("Next", 264, 96, next);
    button("Refresh", 364, 112, refresh);
  }
  static void draw_page() {
    stop_reader();
    touch.clear();
    tft.fill(0, 0, TFT_WIDTH, TFT_HEIGHT, COLOR_BACKGROUND);
    if (revision != card.fb5_gallery_revision) page = 0;
    revision = card.fb5_gallery_revision;
    count = idle_media() ? _MAX(0, card.get_num_items()) : 0;
    if (uint32_t(page) * slots >= uint16_t(count)) page = 0;
    memset(tiles, 0, sizeof(tiles));
    header();
    if (!count) {
      tft.canvas(0, 100, TFT_WIDTH, 60);
      tft.set_background(COLOR_BACKGROUND);
      tft_string.set(!card.isMounted() ? "No SD card" : !idle_media() ? "Printer busy" : "No files");
      tft.add_text(tft_string.center(TFT_WIDTH), tft_string.vcenter(60), COLOR_MENU_TEXT, tft_string);
    }
    for (uint8_t i = 0; i < slots; ++i) {
      const int32_t index = uint32_t(page) * slots + i;
      if (index >= count) break;
      select(index);
      Tile &v = tiles[i];
      strlcpy(v.sfn, card.filename, sizeof(v.sfn));
      strlcpy(v.name, card.longest_filename(), sizeof(v.name));
      v.dir = card.flag.filenameIsDir; v.valid = bool(v.sfn[0]);
      tft.canvas(x(i), y(i), tile_w, tile_h);
      tft.set_background(COLOR_BACKGROUND);
      tft.add_rectangle(0, 0, tile_w, tile_h, COLOR_PROGRESS_FRAME);
      tft_string.set(v.dir ? "Folder" : "Loading...");
      tft.add_text(tft_string.center(tile_w), tft_string.vcenter(98), COLOR_MENU_TEXT, tft_string, tile_w - 8);
      name(i);
      if (v.valid) touch.add_control(CALLBACK, x(i), y(i), tile_w, tile_h, intptr_t(click_tile), i);
      hal.watchdog_refresh();
    }
    tile = scroll_slot = 0; next_scroll = millis() + 1400; next_step = millis();
    ready = true; dirty = false;
  }
  static void start_tile() {
    stop_reader();
    T.offset = T.data_pos = T.data_len = 0;
    T.width = T.height = 0; T.line_len = 0; T.pos = T.len = 0;
    // Use a directory handle copy, never card.openFileRead or the print stream.
    MediaFile dir = card.getWorkDir();
    if (!T.file.open(&dir, tiles[tile].sfn, O_READ) || !T.file.isFile()) { fail(); return; }
    T.stage = SCAN;
  }
  static void step() {
    if (!current()) { if (ready) invalidate(); return; }
    if (revision != card.fb5_gallery_revision) invalidate();
    if (!tft.queue.is_empty() || tft.is_busy()) return;
    if (dirty) { draw_page(); return; }
    if (!idle_media()) { stop_reader(); if (card.isFileOpen() || marlin.printingIsActive()) ui.return_to_status(); return; }
    const millis_t now = millis();
    if (ELAPSED(now, next_scroll)) {
      next_scroll = now + 70;
      name(scroll_slot, true);
      scroll_slot = (scroll_slot + 1) % slots;
      if (!tft.queue.is_empty()) return;
    }
    if (PENDING(now, next_step)) return;
    next_step = now + 2;
    if (tile >= slots || !tiles[tile].valid) return;
    if (tiles[tile].dir || T.stage == DONE || T.stage == MISSING) { ++tile; stop_reader(); return; }
    if (T.stage == DORMANT) { start_tile(); return; }
    if (T.stage == SCAN) {
      for (uint16_t i = 0; i < 512 && T.stage == SCAN; ++i) {
        if (T.offset >= scan_limit) { fail(); break; }
        const int16_t c = raw_byte();
        if (c < 0) { fail(); break; }
        if (c == '\n') scan_line();
        else if (c != '\r' && T.line_len < sizeof(T.line) - 1) T.line[T.line_len++] = char(c);
      }
      return;
    }
    const bool emit = T.outrow < T.outh && T.row == uint32_t(T.outrow) * T.height / T.outh;
    uint16_t outcol = 0;
    for (uint16_t col = 0; col < T.width; ++col) {
      if (!qoi_pixel()) { fail(); return; }
      if (emit && outcol < T.outw && col == uint32_t(outcol) * T.width / T.outw) {
        const uint16_t rgb = T.px[3] < 128 ? COLOR_BACKGROUND
          : uint16_t((T.px[0] & 0xF8) << 8 | (T.px[1] & 0xFC) << 3 | T.px[2] >> 3);
        tft.buffer[outcol++] = ENDIAN_COLOR(rgb);
      }
    }
    if (emit) {
      const uint16_t px = tx() + (tile_thumb - T.outw) / 2, py = ty() + (tile_thumb - T.outh) / 2 + T.outrow++;
      tft.set_window(px, py, px + T.outw - 1, py);
      tft.write_sequence(tft.buffer, T.outw);
    }
    if (++T.row == T.height) { T.file = empty_file; T.stage = DONE; }
  }
}
void fb5_gallery_screen_invalidate() { fb5_gallery::invalidate(); }
void fb5_gallery_draw() {
  // Only tft_idle renders when the prior DMA transaction has finished.
  screen_items = 0;
  menuTopIndex = 0;
  ui.encoderPosition = 0;
  ui.defer_status_screen();
}
