/* os154_merged.ino — ESP32-S3-Touch-LCD-1.54 (SKU 33869) 完整固件
 * v0.3.3: 类型前置 + 手动原型, 规避 Arduino .ino 原型生成器缺陷
 * 适配: esp32 core 3.2.0 + lvgl 9.3.0 + GFX 1.6.0 + ESP32-audioI2S(master)
 */

#include <Arduino.h>
#include <lvgl.h>
#include <Arduino_GFX_Library.h>
#include <Wire.h>
#include <SD_MMC.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_sleep.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <Audio.h>
#include <JPEGDEC.h>
#include <vector>
#include <algorithm>

// ============================================================
// 类型定义 (必须在任何函数之前 — Arduino 原型生成器的要求)
// ============================================================
enum PageId : int { PAGE_HOME=0, PAGE_SETTINGS, PAGE_ABOUT, PAGE_MUSIC_LIST, PAGE_MUSIC_PLAYER };

enum KeyEvent : uint8_t {
  KEY_EV_NONE = 0,
  KEY_EV_PWR_SHORT, KEY_EV_PWR_LONG, KEY_EV_VOLP, KEY_EV_VOLM,
};

struct TrackDetail {
  char title[96];
  char artist[96];
  char album[96];
  uint8_t *jpg;
  size_t   jpg_len;
};

struct LrcLine { uint32_t ms; char text[120]; };

typedef bool (*TrackProvider)(int idx, char *out, size_t maxLen);

// ============================================================
// 前向声明
// ============================================================
void page_open(int id);
void page_pop();
bool power_ui_active();
void statusbar_refresh();
void power_enter_deep_sleep();
void audio_apply_volume();
void audio_cmd_play(int idx);
void audio_cmd_stop();
void audio_cmd_toggle();
void audio_cmd_next();
void audio_cmd_prev();
void audio_cycle_mode();
int  audio_volume();
void sd_lock();
void sd_unlock();
void dialog_close();
void toast_show(const char *txt, int ms);
void toast_volume(int vol);
void confirm_dialog(const char *title, const char *msg, void (*on_ok)());

extern lv_display_t *g_disp;
extern bool g_ui_ready;
extern bool g_font_ok;
extern lv_font_t *g_f16, *g_f20, *g_f28;
#define F16 (g_f16 ? g_f16 : LV_FONT_DEFAULT)
#define F20 (g_f20 ? g_f20 : LV_FONT_DEFAULT)
#define F28 (g_f28 ? g_f28 : LV_FONT_DEFAULT)

/* LVGL 9.3 动画宏兼容层 */
#ifndef LV_SCREEN_LOAD_ANIM_FADE_IN
#define LV_SCREEN_LOAD_ANIM_FADE_IN LV_SCR_LOAD_ANIM_FADE_IN
#endif
#ifndef LV_SCREEN_LOAD_ANIM_FADE_OUT
#define LV_SCREEN_LOAD_ANIM_FADE_OUT LV_SCR_LOAD_ANIM_FADE_OUT
#endif
#ifndef LV_SCREEN_LOAD_ANIM_MOVE_LEFT
#define LV_SCREEN_LOAD_ANIM_MOVE_LEFT LV_SCR_LOAD_ANIM_MOVE_LEFT
#endif
#ifndef LV_SCREEN_LOAD_ANIM_MOVE_RIGHT
#define LV_SCREEN_LOAD_ANIM_MOVE_RIGHT LV_SCR_LOAD_ANIM_MOVE_RIGHT
#endif
#ifndef LV_SCREEN_LOAD_ANIM_OVER_TOP
#define LV_SCREEN_LOAD_ANIM_OVER_TOP LV_SCR_LOAD_ANIM_OVER_TOP
#endif

// ============================================================
// 手动原型 (带自定义类型参数的函数 — 生成器不再自行生成)
// ============================================================
void push_ev(KeyEvent e);
uint8_t keys_pop();
void parse_id3(File &f, TrackDetail &out);
void parse_flac(File &f, TrackDetail &out);
bool meta_extract(const char *path, TrackDetail &out);
bool lrc_load_for(const char *musicPath);
const LrcLine *lrc_at(int i);
void audio_set_provider(TrackProvider p, int size);
void handle_key(KeyEvent ev);

// ============================================================
// config
// ============================================================
#define LCD_DC    45
#define LCD_CS    21
#define LCD_SCK   38
#define LCD_MOSI  39
#define LCD_RST   40
#define LCD_BL    46
#define LCD_W     240
#define LCD_H     240

#define TP_SDA    42
#define TP_SCL    41
#define TP_ADDR   0x15
#define TP_RST   47
#define TP_SWAP_XY  0
#define TP_FLIP_X   0
#define TP_FLIP_Y   0
#define TP_DEBUG    1

#define KEY_BOOT  0
#define KEY_PLUS  4
#define KEY_PWR   5
#define KEY_LONG_MS 1500

#define PIN_BAT_EN  2
#define PIN_BAT_ADC 1
#define PIN_CHG     3
#define BAT_DIVIDER 4.0f

#define PA_CTRL   7
#define I2S_MCLK  8
#define I2S_BCLK  9
#define I2S_WS    10
#define I2S_DIN   11
#define I2S_DOUT  12

#define SD_CLK 16
#define SD_CMD 15
#define SD_D0  17
#define SD_D1  18
#define SD_D2  13
#define SD_D3  14

#define FONT_PATH "/fonts/osfont.ttf"
#define FW_VERSION "v0.3.3"

#define C_BG     0x10141A
#define C_CARD   0x1D2430
#define C_ACCENT 0x4FC3F7
#define C_TEXT   0xE6EAF0
#define C_DIM    0x8A94A6
#define C_WARN   0xFFB74D

// ============================================================
// NVS 存储
// ============================================================
static Preferences prefs;
void store_init()          { prefs.begin("os154", false); }
uint8_t store_get_u8(const char *k, uint8_t def) { return prefs.getUChar(k, def); }
void    store_set_u8(const char *k, uint8_t v)   { prefs.putUChar(k, v); }
bool    store_get_bool(const char *k, bool def)  { return prefs.getBool(k, def); }
void    store_set_bool(const char *k, bool v)    { prefs.putBool(k, v); }
void    store_factory()                          { prefs.clear(); }

// ============================================================
// 电源 HAL
// ============================================================
void power_hal_init() {
  pinMode(PIN_BAT_EN, OUTPUT);
  digitalWrite(PIN_BAT_EN, HIGH);
  pinMode(PIN_CHG, INPUT_PULLUP);
  analogReadResolution(12);
}

int bat_voltage_mv() {
  uint32_t acc = 0;
  for (int i = 0; i < 8; i++) acc += analogReadMilliVolts(PIN_BAT_ADC);
  uint32_t mv = (acc / 8) * BAT_DIVIDER;
  if (mv < 2500 || mv > 5000) return 0;
  return mv;
}

int bat_percent() {
  int mv = bat_voltage_mv();
  if (!mv) return -1;
  struct P { int mv, pct; };
  const P tbl[] = { {3300,0},{3500,8},{3600,20},{3700,40},{3800,60},{3900,80},{4150,100} };
  if (mv <= tbl[0].mv) return 0;
  if (mv >= tbl[6].mv) return 100;
  for (int i = 0; i < 6; i++)
    if (mv < tbl[i+1].mv)
      return tbl[i].pct + (mv - tbl[i].mv) * (tbl[i+1].pct - tbl[i].pct) / (tbl[i+1].mv - tbl[i].mv);
  return 100;
}

bool bat_charging() { return digitalRead(PIN_CHG) == LOW; }

// ============================================================
// 按键
// ============================================================
struct KState { uint8_t pin; bool down; uint32_t t_down; bool long_fired; };
static KState ks[3] = { {KEY_BOOT,false,0,false}, {KEY_PLUS,false,0,false}, {KEY_PWR,false,0,false} };
static KeyEvent evq[8]; static uint8_t qh = 0, qt = 0;

void push_ev(KeyEvent e) { if ((uint8_t)(qh - qt) < 8) evq[qh++ & 7] = e; }

void keys_init() { for (auto &k : ks) pinMode(k.pin, INPUT_PULLUP); }

void keys_poll() {
  uint32_t now = millis();
  for (int i = 0; i < 3; i++) {
    bool raw = (digitalRead(ks[i].pin) == LOW);
    if (raw && !ks[i].down) { ks[i].down = true; ks[i].t_down = now; ks[i].long_fired = false; }
    else if (!raw && ks[i].down) {
      ks[i].down = false;
      if (!ks[i].long_fired && now - ks[i].t_down > 30)
        push_ev(i == 2 ? KEY_EV_PWR_SHORT : (i == 1 ? KEY_EV_VOLP : KEY_EV_VOLM));
    } else if (raw && ks[i].down && !ks[i].long_fired && now - ks[i].t_down > KEY_LONG_MS) {
      ks[i].long_fired = true;
      if (i == 2) push_ev(KEY_EV_PWR_LONG);
    }
  }
}
uint8_t keys_pop() {
  if (qt == qh) return 0;
  return (uint8_t)evq[qt++ & 7];
}

// ============================================================
// 显示
// ============================================================
Arduino_DataBus *bus = new Arduino_ESP32SPI(LCD_DC, LCD_CS, LCD_SCK, LCD_MOSI, GFX_NOT_DEFINED);
Arduino_GFX *gfx = new Arduino_ST7789(bus, LCD_RST, 0, true, 240, 240);
lv_display_t *g_disp = NULL;
bool g_ui_ready = false;
static int s_bl = 0;

static uint32_t millis_cb(void) { return millis(); }
static void disp_flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) {
  uint32_t w = lv_area_get_width(a), h = lv_area_get_height(a);
  gfx->draw16bitRGBBitmap(a->x1, a->y1, (uint16_t *)px, w, h);
  lv_disp_flush_ready(d);
}

void display_init() {
  if (!gfx->begin()) Serial.println("gfx begin FAILED");
  gfx->fillScreen(RGB565_BLACK);
  ledcAttach(LCD_BL, 5000, 8);
  backlight_set(0);
  lv_init();
  lv_tick_set_cb(millis_cb);
  uint32_t bufSize = LCD_W * 120;
  lv_color_t *buf = (lv_color_t *)heap_caps_malloc(bufSize * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!buf) buf = (lv_color_t *)heap_caps_malloc(bufSize * 2, MALLOC_CAP_8BIT);
  if (!buf) { Serial.println("LVGL buf FAILED"); return; }
  g_disp = lv_display_create(LCD_W, LCD_H);
  lv_display_set_flush_cb(g_disp, disp_flush);
  lv_display_set_buffers(g_disp, buf, NULL, bufSize * 2, LV_DISPLAY_RENDER_MODE_PARTIAL);
}

void backlight_set(int pct) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  ledcWrite(LCD_BL, (uint32_t)pct * 255 / 100);
  s_bl = pct;
}
int  backlight_get() { return s_bl; }

// ============================================================
// 触摸 CST816
// ============================================================
static uint8_t s_tp_addr = 0;   // 实际探测到的触摸芯片地址

// 扫描触摸芯片: 常见地址优先, 全总线扫描兜底(避开音频/IMU)
static uint8_t tp_scan() {
  const uint8_t known[] = {0x15, 0x38, 0x14};   // CST816 / FT6336 / FT5x06
  for (int i = 0; i < 3; i++) {
    Wire.beginTransmission(known[i]);
    if (Wire.endTransmission() == 0) return known[i];
  }
  for (uint8_t a = 1; a < 127; a++) {
    if (a == 0x18 || a == 0x40 || a == 0x41 || a == 0x42 || a == 0x43 || a == 0x6A || a == 0x6B) continue;
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) return a;
  }
  return 0;
}

static void touch_cb(lv_indev_t *, lv_indev_data_t *data) {
  if (!s_tp_addr) { data->state = LV_INDEV_STATE_RELEASED; return; }
  uint8_t r[6];
  Wire.beginTransmission(s_tp_addr);
  Wire.write(0x01);                    // 从 GestureID 开始连读 6 字节
  if (Wire.endTransmission() != 0 || Wire.requestFrom((int)s_tp_addr, (int)6) != 6) {
    data->state = LV_INDEV_STATE_RELEASED;
    return;
  }
  for (int i = 0; i < 6; i++) r[i] = Wire.read();
  // 布局: [Gesture, FingerNum, XH, XL, YH, YL]
  int pts = r[1] & 0x0F;
  if (pts > 2) pts = 0;
  int x = ((r[2] & 0x0F) << 8) | r[3];
  int y = ((r[4] & 0x0F) << 8) | r[5];
#if TP_DEBUG
  static uint32_t last = 0;
  if (millis() - last > 300) {
    Serial.printf("TP: %02X %02X %02X %02X %02X %02X -> n=%d x=%d y=%d\n",
                  r[0], r[1], r[2], r[3], r[4], r[5], pts, x, y);
    last = millis();
  }
#endif
  if (pts >= 1 && x < 240 && y < 240) {
#if TP_SWAP_XY
    int t = x; x = y; y = t;
#endif
#if TP_FLIP_X
    x = LCD_W - 1 - x;
#endif
#if TP_FLIP_Y
    y = LCD_H - 1 - y;
#endif
    data->point.x = x;
    data->point.y = y;
    data->state = LV_INDEV_STATE_PRESSED;
  } else data->state = LV_INDEV_STATE_RELEASED;
}

void touch_init() {
  // 先给触摸芯片一个干净的复位脉冲 (TP_RST=GPIO47)
  pinMode(TP_RST, OUTPUT);
  digitalWrite(TP_RST, LOW);
  delay(10);
  digitalWrite(TP_RST, HIGH);
  delay(100);                      // CST816 复位后需要稳定时间

  Wire.begin(TP_SDA, TP_SCL);
  Wire.setClock(400000);
  s_tp_addr = tp_scan();
  if (!s_tp_addr) {
    Serial.println("touch: NO device on TP bus (41/42)!");
    return;
  }
  Serial.printf("touch: device found at 0x%02X\n", s_tp_addr);
  if (s_tp_addr == 0x15) {         // CST816: 关闭2秒自动休眠
    Wire.beginTransmission(0x15);
    Wire.write(0xF9); Wire.write(0xFF);
    Wire.endTransmission();
  }
  lv_indev_t *indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, touch_cb);
  lv_indev_set_display(indev, g_disp);
}


// ============================================================
// 字体 (SD卡TTF流式加载, 不占RAM; 需 lv_conf.h 开 FILE_SUPPORT)
// ============================================================
lv_font_t *g_f16 = NULL, *g_f20 = NULL, *g_f28 = NULL;
bool g_font_ok = false;
static lv_fs_drv_t s_sd_drv;
static uint8_t *s_font_ram = NULL;   // 字体常驻PSRAM

static void *sd_fs_open(lv_fs_drv_t *, const char *path, lv_fs_mode_t) {
  File *f = new File();
  sd_lock();
  *f = SD_MMC.open(path, FILE_READ);
  sd_unlock();
  if (!*f) { delete f; return NULL; }
  return f;
}
static lv_fs_res_t sd_fs_close(lv_fs_drv_t *, void *file_p) {
  File *f = (File *)file_p;
  sd_lock();
  f->close();
  sd_unlock();
  delete f;
  return LV_FS_RES_OK;
}
static lv_fs_res_t sd_fs_read(lv_fs_drv_t *, void *file_p, void *buf, uint32_t btr, uint32_t *br) {
  sd_lock();
  *br = ((File *)file_p)->read((uint8_t *)buf, btr);
  sd_unlock();
  return LV_FS_RES_OK;
}
static lv_fs_res_t sd_fs_seek(lv_fs_drv_t *, void *file_p, uint32_t pos, lv_fs_whence_t whence) {
  sd_lock();
  File *f = (File *)file_p;
  if (whence == LV_FS_SEEK_SET) f->seek(pos, SeekSet);
  else if (whence == LV_FS_SEEK_CUR) f->seek(pos, SeekCur);
  else f->seek(pos, SeekEnd);
  sd_unlock();
  return LV_FS_RES_OK;
}
static lv_fs_res_t sd_fs_tell(lv_fs_drv_t *, void *file_p, uint32_t *pos_p) {
  sd_lock();
  *pos_p = ((File *)file_p)->position();
  sd_unlock();
  return LV_FS_RES_OK;
}

void font_mgr_init() {
  SD_MMC.setPins(SD_CLK, SD_CMD, SD_D0, SD_D1, SD_D2, SD_D3);
  if (!SD_MMC.begin()) { Serial.println("SD mount FAILED"); return; }

  // 一次性把字体读进PSRAM: 之后所有字形渲染走内存, 不再碰SD
  File ff = SD_MMC.open(FONT_PATH, FILE_READ);
  if (!ff) { Serial.println("font file missing"); return; }
  size_t fsz = ff.size();
  Serial.printf("font file %u bytes\n", (unsigned)fsz);
  bool ram_ok = false;
  if (fsz > 1024 && fsz <= 8 * 1024 * 1024) {          // 上限6MB, 防止挤爆PSRAM
    s_font_ram = (uint8_t *)heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM);
    if (s_font_ram) ram_ok = (ff.read(s_font_ram, fsz) == fsz);
  }
  ff.close();
  Serial.printf("PSRAM free after malloc: %u KB\n",
              (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

  Serial.println(ram_ok ? "font loaded to PSRAM" : "font RAM load FAILED -> file mode");

  lv_fs_drv_init(&s_sd_drv);
  s_sd_drv.letter = 'S';
  s_sd_drv.open_cb = sd_fs_open;
  s_sd_drv.close_cb = sd_fs_close;
  s_sd_drv.read_cb = sd_fs_read;
  s_sd_drv.seek_cb = sd_fs_seek;
  s_sd_drv.tell_cb = sd_fs_tell;
  lv_fs_drv_register(&s_sd_drv);

  if (ram_ok) {   // 内存模式: 快
    g_f16 = lv_tiny_ttf_create_data(s_font_ram, fsz, 16);
    g_f20 = lv_tiny_ttf_create_data(s_font_ram, fsz, 20);
    g_f28 = lv_tiny_ttf_create_data(s_font_ram, fsz, 28);
  } else {        // 兜底: 退回原来的文件流模式(慢但能用)
    g_f16 = lv_tiny_ttf_create_file("S:" FONT_PATH, 16);
    g_f20 = lv_tiny_ttf_create_file("S:" FONT_PATH, 20);
    g_f28 = lv_tiny_ttf_create_file("S:" FONT_PATH, 28);
  }
  if (g_f16) g_f16->fallback = &lv_font_montserrat_14;
  if (g_f20) g_f20->fallback = &lv_font_montserrat_14;
  if (g_f28) g_f28->fallback = &lv_font_montserrat_14;
  g_font_ok = (g_f16 && g_f20 && g_f28);
  Serial.println(g_font_ok ? "font OK" : "tiny_ttf FAILED");
}

// ============================================================
// UI 公共 (Toast / 音量提示 / 确认框)
// ============================================================
static lv_obj_t *s_toast = NULL;
static lv_timer_t *s_toast_t = NULL;
static void toast_kill(lv_timer_t *t) {
  if (s_toast && lv_obj_is_valid(s_toast)) { lv_obj_del(s_toast); s_toast = NULL; }
  lv_timer_del(t); s_toast_t = NULL;
}
void toast_show(const char *txt, int ms) {
  if (!power_ui_active()) return;
  if (s_toast_t) { lv_timer_del(s_toast_t); s_toast_t = NULL; }
  if (s_toast && lv_obj_is_valid(s_toast)) lv_obj_del(s_toast);
  s_toast = lv_obj_create(lv_layer_top());
  lv_obj_set_size(s_toast, 220, 34);
  lv_obj_align(s_toast, LV_ALIGN_TOP_MID, 0, 32);
  lv_obj_set_style_bg_color(s_toast, lv_color_hex(0x2A323E), 0);
  lv_obj_set_style_radius(s_toast, 17, 0);
  lv_obj_set_style_border_width(s_toast, 0, 0);
  lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *l = lv_label_create(s_toast);
  lv_label_set_text(l, txt);
  lv_obj_set_style_text_font(l, F16, 0);
  lv_obj_center(l);
  s_toast_t = lv_timer_create(toast_kill, ms, NULL);
}

static lv_obj_t *s_vdlg = NULL;
static lv_timer_t *s_vdlg_t = NULL;
static void vdlg_kill(lv_timer_t *t) {
  if (s_vdlg && lv_obj_is_valid(s_vdlg)) { lv_obj_del(s_vdlg); s_vdlg = NULL; }
  lv_timer_del(t); s_vdlg_t = NULL;
}
void toast_volume(int vol) {
  if (!power_ui_active()) return;
  if (s_vdlg_t) { lv_timer_del(s_vdlg_t); s_vdlg_t = NULL; }
  if (s_vdlg && lv_obj_is_valid(s_vdlg)) lv_obj_del(s_vdlg);
  s_vdlg = lv_obj_create(lv_layer_top());
  lv_obj_set_size(s_vdlg, 130, 90);
  lv_obj_align(s_vdlg, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(s_vdlg, lv_color_hex(0x2A323E), 0);
  lv_obj_set_style_bg_opa(s_vdlg, LV_OPA_80, 0);
  lv_obj_set_style_radius(s_vdlg, 16, 0);
  lv_obj_set_style_border_width(s_vdlg, 0, 0);
  lv_obj_clear_flag(s_vdlg, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *ic = lv_label_create(s_vdlg);
  lv_label_set_text(ic, vol == 0 ? LV_SYMBOL_MUTE : (vol > 55 ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_VOLUME_MID));
  lv_obj_set_style_text_font(ic, F20, 0);
  lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 8);
  lv_obj_t *l = lv_label_create(s_vdlg);
  lv_label_set_text_fmt(l, "%d", vol);
  lv_obj_set_style_text_font(l, F20, 0);
  lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 36);
  lv_obj_t *bar = lv_bar_create(s_vdlg);
  lv_obj_set_size(bar, 100, 8);
  lv_bar_set_range(bar, 0, 100);
  lv_bar_set_value(bar, vol, LV_ANIM_OFF);
  lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -10);
  s_vdlg_t = lv_timer_create(vdlg_kill, 1800, NULL);
}

static lv_obj_t *s_dlg = NULL;
static void (*s_dlg_ok_cb)() = NULL;
static void dlg_btn_cb(lv_event_t *e) {
  bool ok = (bool)(intptr_t)lv_event_get_user_data(e);
  if (ok && s_dlg_ok_cb) { void (*cb)() = s_dlg_ok_cb; dialog_close(); cb(); }
  else dialog_close();
}
void dialog_close() {
  if (s_dlg && lv_obj_is_valid(s_dlg)) { lv_obj_del(s_dlg); s_dlg = NULL; }
  s_dlg_ok_cb = NULL;
}
void confirm_dialog(const char *title, const char *msg, void (*on_ok)()) {
  if (!power_ui_active()) return;
  dialog_close();
  s_dlg_ok_cb = on_ok;
  s_dlg = lv_obj_create(lv_layer_top());
  lv_obj_set_size(s_dlg, LCD_W, LCD_H);
  lv_obj_set_style_bg_color(s_dlg, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(s_dlg, LV_OPA_70, 0);
  lv_obj_set_style_border_width(s_dlg, 0, 0);
  lv_obj_clear_flag(s_dlg, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *card = lv_obj_create(s_dlg);
  lv_obj_set_size(card, 210, 170);
  lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(card, lv_color_hex(0x242C38), 0);
  lv_obj_set_style_radius(card, 14, 0);
  lv_obj_set_style_border_width(card, 0, 0);
  lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *lt = lv_label_create(card);
  lv_label_set_text(lt, title);
  lv_obj_set_style_text_font(lt, F20, 0);
  lv_obj_set_style_text_color(lt, lv_color_hex(C_ACCENT), 0);
  lv_obj_align(lt, LV_ALIGN_TOP_MID, 0, 10);
  lv_obj_t *lm = lv_label_create(card);
  lv_label_set_text(lm, msg);
  lv_obj_set_style_text_font(lm, F16, 0);
  lv_label_set_long_mode(lm, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(lm, 186);
  lv_obj_align(lm, LV_ALIGN_TOP_MID, 0, 40);
  lv_obj_t *bc = lv_button_create(card);
  lv_obj_set_size(bc, 80, 34);
  lv_obj_align(bc, LV_ALIGN_BOTTOM_LEFT, 8, -8);
  lv_obj_set_style_bg_color(bc, lv_color_hex(0x3A4452), 0);
  lv_obj_add_event_cb(bc, dlg_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)false);
  lv_obj_t *lc = lv_label_create(bc);
  lv_label_set_text(lc, "取消");
  lv_obj_set_style_text_font(lc, F16, 0);
  lv_obj_center(lc);
  lv_obj_t *bo = lv_button_create(card);
  lv_obj_set_size(bo, 80, 34);
  lv_obj_align(bo, LV_ALIGN_BOTTOM_RIGHT, -8, -8);
  lv_obj_set_style_bg_color(bo, lv_color_hex(0xB3544A), 0);
  lv_obj_add_event_cb(bo, dlg_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)true);
  lv_obj_t *lo = lv_label_create(bo);
  lv_label_set_text(lo, "确认");
  lv_obj_set_style_text_font(lo, F16, 0);
  lv_obj_center(lo);
}

// ============================================================
// 元数据 (ID3/FLAC)
// ============================================================
static void put_utf8(char *&o, uint32_t cp) {
  if (cp < 0x80) *o++ = cp;
  else if (cp < 0x800) { *o++ = 0xC0 | (cp >> 6); *o++ = 0x80 | (cp & 0x3F); }
  else if (cp < 0x10000) { *o++ = 0xE0 | (cp >> 12); *o++ = 0x80 | ((cp >> 6) & 0x3F); *o++ = 0x80 | (cp & 0x3F); }
  else { *o++ = 0xF0 | (cp >> 18); *o++ = 0x80 | ((cp >> 12) & 0x3F); *o++ = 0x80 | ((cp >> 6) & 0x3F); *o++ = 0x80 | (cp & 0x3F); }
}

static void decode_text(const uint8_t *d, size_t n, char *out, size_t outn) {
  if (!d || !n) { out[0] = 0; return; }
  char *o = out, *end = out + outn - 4;
  uint8_t enc = d[0]; d++; n--;
  if (enc == 0) {
    for (size_t i = 0; i < n && o < end; i++) put_utf8(o, d[i]);
  } else if (enc == 3) {
    size_t m = n < outn - 1 ? n : outn - 1;
    memcpy(out, d, m); o = out + m;
  } else {
    bool le = (enc == 1);
    if (enc == 1 && n >= 2 && d[0] == 0xFF && d[1] == 0xFE) { d += 2; n -= 2; }
    for (size_t i = 0; i + 1 < n && o < end; i += 2) {
      uint32_t u = le ? (d[i] | (d[i+1] << 8)) : ((d[i] << 8) | d[i+1]);
      if (u >= 0xD800 && u <= 0xDBFF && i + 3 < n) {
        uint32_t lo = le ? (d[i+2] | (d[i+3] << 8)) : ((d[i+2] << 8) | d[i+3]);
        if (lo >= 0xDC00 && lo <= 0xDFFF) { u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
      }
      put_utf8(o, u);
    }
  }
  *o = 0;
  char *s = out; while (*s == ' ') s++;
  if (s != out) memmove(out, s, strlen(s) + 1);
  char *e = out + strlen(out);
  while (e > out && e[-1] == ' ') *--e = 0;
}

static bool str_icontains(const char *hay, const char *needle) {
  int nh = strlen(hay), nn = strlen(needle);
  if (nn > nh) return false;
  for (int i = 0; i <= nh - nn; i++) {
    int k = 0;
    while (k < nn && tolower(hay[i+k]) == tolower(needle[k])) k++;
    if (k == nn) return true;
  }
  return false;
}

void parse_id3(File &f, TrackDetail &out) {
  uint8_t h[10];
  if (f.read(h, 10) != 10) return;
  if (memcmp(h, "ID3", 3) != 0) return;
  bool v4 = (h[3] >= 4);
  uint32_t tagsz = ((h[6] & 0x7F) << 21) | ((h[7] & 0x7F) << 14) | ((h[8] & 0x7F) << 7) | (h[9] & 0x7F);
  uint32_t pos = 10, end = 10 + tagsz;
  while (pos + 10 <= end) {
    f.seek(pos);
    uint8_t fh[10];
    if (f.read(fh, 10) != 10) break;
    if (fh[0] == 0) break;
    char id[5] = {0};
    memcpy(id, fh, 4);
    uint32_t sz;
    if (v4) sz = ((fh[4] & 0x7F) << 21) | ((fh[5] & 0x7F) << 14) | ((fh[6] & 0x7F) << 7) | (fh[7] & 0x7F);
    else    sz = (fh[4] << 24) | (fh[5] << 16) | (fh[6] << 8) | fh[7];
    pos += 10;
    if (sz == 0 || pos + sz > end) break;
    if (!strcmp(id, "TIT2") || !strcmp(id, "TPE1") || !strcmp(id, "TALB")) {
      uint8_t *buf = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_8BIT);
      if (buf) {
        f.read(buf, sz);
        char dst[96];
        decode_text(buf, sz, dst, sizeof(dst));
        if      (!strcmp(id, "TIT2")) strncpy(out.title,  dst, sizeof(out.title) - 1);
        else if (!strcmp(id, "TPE1")) strncpy(out.artist, dst, sizeof(out.artist) - 1);
        else                          strncpy(out.album,  dst, sizeof(out.album) - 1);
        free(buf);
      }
    } else if (!strcmp(id, "APIC") && !out.jpg) {
      uint8_t *buf = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_8BIT);
      if (buf) {
        f.read(buf, sz);
        uint8_t enc = buf[0];
        size_t i = 1;
        while (i < sz && buf[i]) i++;
        bool isjpg = (i > 1 && i + 2 < sz &&
                      (str_icontains((const char *)buf + 1, "jpeg") || str_icontains((const char *)buf + 1, "jpg")));
        i++;
        i++;
        if (enc >= 1 && enc <= 2) {
          while (i + 1 < sz && !(buf[i] == 0 && buf[i+1] == 0)) i++;
          i += 2;
        } else {
          while (i < sz && buf[i]) i++;
          i++;
        }
        if (isjpg && i < sz) {
          out.jpg = (uint8_t *)heap_caps_malloc(sz - i, MALLOC_CAP_SPIRAM);
          if (out.jpg) { memcpy(out.jpg, buf + i, sz - i); out.jpg_len = sz - i; }
        }
        free(buf);
      }
    }
    pos += sz;
  }
}

void parse_flac(File &f, TrackDetail &out) {
  f.seek(4);
  for (;;) {
    uint8_t bh[4];
    if (f.read(bh, 4) != 4) break;
    bool last = bh[0] & 0x80;
    uint8_t type = bh[0] & 0x7F;
    uint32_t len = (bh[1] << 16) | (bh[2] << 8) | bh[3];
    if (type == 4 && len < 65536) {
      uint8_t *b = (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_8BIT);
      if (b) {
        f.read(b, len);
        uint32_t p = 0;
        auto rd32 = [&](uint32_t &v) { if (p + 4 > len) return false; v = b[p] | (b[p+1]<<8) | (b[p+2]<<16) | (b[p+3]<<24); p += 4; return true; };
        uint32_t vlen; rd32(vlen); p += vlen;
        uint32_t cnt;  rd32(cnt);
        for (uint32_t k = 0; k < cnt && p < len; k++) {
          uint32_t cl; rd32(cl);
          if (p + cl > len) break;
          char key[16] = {0}; size_t ki = 0;
          uint32_t q = p;
          while (q < p + cl && ki < 15 && b[q] != '=') key[ki++] = toupper(b[q++]);
          if (q < p + cl && b[q] == '=') {
            q++;
            size_t vn = p + cl - q;
            char dst[96];
            size_t m = vn < sizeof(dst) - 1 ? vn : sizeof(dst) - 1;
            memcpy(dst, b + q, m); dst[m] = 0;
            if      (!strcmp(key, "TITLE"))  strncpy(out.title,  dst, sizeof(out.title) - 1);
            else if (!strcmp(key, "ARTIST")) strncpy(out.artist, dst, sizeof(out.artist) - 1);
            else if (!strcmp(key, "ALBUM"))  strncpy(out.album,  dst, sizeof(out.album) - 1);
          }
          p += cl;
        }
        free(b);
      } else f.seek(f.position() + len);
    } else if (type == 6 && len < 1048576 && !out.jpg) {
      uint8_t *b = (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_8BIT);
      if (b) {
        f.read(b, len);
        uint32_t p = 4;
        auto rd32 = [&](uint32_t &v) { if (p + 4 > len) return false; v = (b[p]<<24)|(b[p+1]<<16)|(b[p+2]<<8)|b[p+3]; p += 4; return true; };
        uint32_t mlen; rd32(mlen);
        bool isjpg = (mlen < 64 && p + mlen < len && str_icontains((const char *)b + p, "jpeg"));
        p += mlen;
        uint32_t dlen; rd32(dlen); p += dlen;
        p += 16;
        uint32_t dlen2;
        if (isjpg && rd32(dlen2) && dlen2 <= len - p) {
          out.jpg = (uint8_t *)heap_caps_malloc(dlen2, MALLOC_CAP_SPIRAM);
          if (out.jpg) { memcpy(out.jpg, b + p, dlen2); out.jpg_len = dlen2; }
        }
        free(b);
      } else f.seek(f.position() + len);
    } else {
      f.seek(f.position() + len);
    }
    if (last) break;
  }
}

bool meta_extract(const char *path, TrackDetail &out) {
  memset(&out, 0, sizeof(out));
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) return false;
  uint8_t magic[4] = {0};
  f.read(magic, 4);
  f.seek(0);
  if (!memcmp(magic, "ID3", 3)) parse_id3(f, out);
  else if (!memcmp(magic, "fLaC", 4)) parse_flac(f, out);
  f.close();
  if (!out.title[0]) {
    const char *s = strrchr(path, '/');
    s = s ? s + 1 : path;
    size_t n = strlen(s);
    if (n > 90) n = 90;
    strncpy(out.title, s, n); out.title[n] = 0;
    char *dot = strrchr(out.title, '.');
    if (dot && dot != out.title) {
      *dot = 0;
      for (char *c = out.title; *c; c++) if (*c == '_') *c = ' ';
    }
  }
  return true;
}

// ============================================================
// LRC 歌词
// ============================================================
static std::vector<LrcLine> s_lines;

static bool parse_tag(const char *s, uint32_t &ms, const char *&next) {
  if (*s != '[') return false;
  int mm = 0, ss = 0, xx = 0;
  char tail;
  if (sscanf(s + 1, "%d:%d.%d%c", &mm, &ss, &xx, &tail) >= 3) {}
  else if (sscanf(s + 1, "%d:%d%c", &mm, &ss, &tail) >= 2) { xx = 0; }
  else return false;
  ms = (uint32_t)mm * 60000 + ss * 1000 + xx * 10;
  const char *c = strchr(s + 1, ']');
  next = c ? c + 1 : NULL;
  return true;
}

bool lrc_load_for(const char *musicPath) {
  s_lines.clear();
  char lrcPath[280];
  strncpy(lrcPath, musicPath, sizeof(lrcPath) - 5);
  lrcPath[sizeof(lrcPath) - 5] = 0;
  char *dot = strrchr(lrcPath, '.');
  if (dot) strcpy(dot, ".lrc"); else strcat(lrcPath, ".lrc");
  File f = SD_MMC.open(lrcPath, FILE_READ);
  if (!f) return false;
  size_t sz = f.size();
  if (sz > 262144) { f.close(); return false; }
  uint8_t *buf = (uint8_t *)heap_caps_malloc(sz + 1, MALLOC_CAP_SPIRAM);
  if (!buf) { f.close(); return false; }
  f.read(buf, sz); buf[sz] = 0;
  f.close();
  char *save = NULL;
  for (char *line = strtok_r((char *)buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
    const char *p = line;
    uint32_t ms = 0;
    const char *txt = NULL;
    bool any = false;
    while (parse_tag(p, ms, txt)) { any = true; p = txt; }
    if (!any || !p || !*p) continue;
    LrcLine L;
    L.ms = ms;
    strncpy(L.text, p, sizeof(L.text) - 1);
    L.text[sizeof(L.text) - 1] = 0;
    s_lines.push_back(L);
  }
  free(buf);
  std::sort(s_lines.begin(), s_lines.end(), [](const LrcLine &a, const LrcLine &b) { return a.ms < b.ms; });
  return s_lines.size() > 0;
}
int lrc_count() { return (int)s_lines.size(); }
const LrcLine *lrc_at(int i) { return (i >= 0 && i < (int)s_lines.size()) ? &s_lines[i] : NULL; }
int lrc_index_for(uint32_t ms) {
  int lo = 0, hi = (int)s_lines.size() - 1, ans = -1;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    if (s_lines[mid].ms <= ms) { ans = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  return ans;
}

// ============================================================
// JPG 解码 -> LVGL 图片
// ============================================================
static uint16_t *s_pix = NULL;
static int s_ox, s_oy;
static int draw_cb(JPEGDRAW *p) {
  int y = p->y + s_oy;
  if (y < 0 || y >= 240) return 1;
  for (int r = 0; r < p->iHeight; r++) {
    int yy = y + r;
    if (yy >= 240) break;
    int x = p->x + s_ox;
    int w = p->iWidth;
    if (x < 0) { w += x; x = 0; }
    if (x + w > 240) w = 240 - x;
    if (w <= 0) continue;
    memcpy(s_pix + yy * 240 + x, p->pPixels + (r * p->iWidth) + (x - (p->x + s_ox)), w * 2);
  }
  return 1;
}

lv_image_dsc_t *jpg_to_lv_image(const uint8_t *jpg, size_t len) {
  if (!jpg || !len) return NULL;
  if (!s_pix) s_pix = (uint16_t *)heap_caps_malloc(240 * 240 * 2, MALLOC_CAP_SPIRAM);
  if (!s_pix) return NULL;
  memset(s_pix, 0, 240 * 240 * 2);
  JPEGDEC jd;
  if (!jd.openRAM((uint8_t *)jpg, (int)len, draw_cb)) return NULL;
  int w = jd.getWidth(), h = jd.getHeight();
  int opt = 0;
  int m = w > h ? w : h;
  if (m > 480) opt = JPEG_SCALE_EIGHTH;
  else if (m > 240) opt = JPEG_SCALE_HALF;
  int sw = opt == JPEG_SCALE_EIGHTH ? (w + 7) >> 3 : (opt == JPEG_SCALE_HALF ? (w + 1) >> 1 : w);
  int sh = opt == JPEG_SCALE_EIGHTH ? (h + 7) >> 3 : (opt == JPEG_SCALE_HALF ? (h + 1) >> 1 : h);
  s_ox = (240 - sw) / 2; if (s_ox < 0) s_ox = 0;
  s_oy = (240 - sh) / 2; if (s_oy < 0) s_oy = 0;
  bool ok = jd.decode(0, 0, opt);
  jd.close();
  if (!ok) return NULL;
  static lv_image_dsc_t dsc;
  memset(&dsc, 0, sizeof(dsc));
  dsc.header.cf = LV_COLOR_FORMAT_RGB565;
  dsc.header.w = 240;
  dsc.header.h = 240;
  dsc.header.stride = 480;
  dsc.data_size = 240 * 240 * 2;
  dsc.data = (const uint8_t *)s_pix;
  return &dsc;
}

// ============================================================
// 音频引擎 (Core 1) + ES8311
// ============================================================
static Audio s_audio;
static SemaphoreHandle_t s_sdMux = NULL;
static TaskHandle_t s_taskH = NULL;
static TrackProvider s_prov = NULL;
static volatile int s_plsize = 0;
static volatile int s_idx = -1;
static volatile uint8_t s_mode = 0;   // 0=列表循环 1=单曲
enum Cmd : uint8_t { C_NONE, C_PLAY, C_TOGGLE, C_NEXT, C_PREV, C_STOP };
static volatile Cmd s_cmd = C_NONE;
static volatile int s_cmd_arg = 0;
static volatile uint8_t s_status = 0; // 0=IDLE 1=PLAYING 2=PAUSED
static volatile int s_cur_ms = 0, s_len_ms = 0;
static volatile uint8_t s_vol = 60;
static char s_title[96] = {0}, s_artist[96] = {0};
static volatile uint32_t s_meta_ver = 0;
static uint8_t *s_cover = NULL;
static volatile size_t s_cover_len = 0;
static volatile uint32_t s_cover_gen = 0;

void sd_lock()   { if (s_sdMux) xSemaphoreTake(s_sdMux, portMAX_DELAY); }
void sd_unlock() { if (s_sdMux) xSemaphoreGive(s_sdMux); }
void audio_set_provider(TrackProvider p, int size) { s_prov = p; s_plsize = size; }
void audio_set_playlist_size(int n) { s_plsize = n; }
int  audio_playlist_size() { return s_plsize; }
uint8_t audio_status_raw() { return s_status; }
const char *audio_title()  { return s_title; }
const char *audio_artist() { return s_artist; }
int  audio_cur_ms()  { return s_cur_ms; }
int  audio_len_ms()  { return s_len_ms; }
int  audio_index()   { return s_idx; }
bool audio_has_track() { return s_idx >= 0; }
int  audio_volume()  { return s_vol; }
uint8_t audio_mode_raw() { return s_mode; }
const uint8_t *audio_cover(size_t &len, uint32_t &gen) { len = s_cover_len; gen = s_cover_gen; return s_cover; }
uint32_t audio_meta_ver() { return s_meta_ver; }

static bool es8311_write(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(0x18);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}
static bool es8311_codec_init() {
  Wire.beginTransmission(0x18);
  Wire.write(0x00);
  if (Wire.endTransmission() != 0) return false;
  Wire.requestFrom((int)0x18, 1);
  if (!Wire.available()) return false;
  uint8_t id = Wire.read();
  if (id == 0x00 || id == 0xFF) return false;
  Serial.printf("ES8311 chipID=0x%02X\n", id);
  es8311_write(0x00, 0x1F); delay(20);
  es8311_write(0x00, 0x80);
  es8311_write(0x01, 0x3F);
  es8311_write(0x02, 0x00);
  es8311_write(0x03, 0x80);
  es8311_write(0x04, 0x80);
  es8311_write(0x05, 0x01);
  es8311_write(0x06, 0x03);
  es8311_write(0x07, 0x00);
  es8311_write(0x08, 0xFF);
  es8311_write(0x09, 0x0C);
  es8311_write(0x0A, 0x0C);
  es8311_write(0x0D, 0x01);
  es8311_write(0x0E, 0x02);
  es8311_write(0x12, 0x00);
  es8311_write(0x13, 0x10);
  es8311_write(0x1C, 0x6A);
  es8311_write(0x32, 0xBF);
  return true;
}
static void es8311_set_volume(int pct) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  es8311_write(0x31, pct == 0 ? 0x60 : 0x00);
  es8311_write(0x32, pct == 0 ? 0 : (uint8_t)(pct * 256 / 100 - 1));
}

void audio_apply_volume() {
  s_vol = store_get_u8("volume", 60);
  es8311_set_volume(s_vol);
}
void audio_cycle_mode() { s_mode = s_mode ? 0 : 1; }

static void pa_on(bool on) { pinMode(PA_CTRL, OUTPUT); digitalWrite(PA_CTRL, on ? HIGH : LOW); }

static void do_play(int idx) {
  if (!s_prov || s_plsize <= 0) return;
  if (idx < 0) idx = s_plsize - 1;
  if (idx >= s_plsize) idx = 0;
  char path[280];
  if (!s_prov(idx, path, sizeof(path))) return;
  sd_lock();
  if (s_cover) { heap_caps_free(s_cover); s_cover = NULL; s_cover_len = 0; }
  s_cover_gen++;
  TrackDetail d;
  meta_extract(path, d);
  strncpy(s_title, d.title, sizeof(s_title) - 1);   s_title[sizeof(s_title) - 1] = 0;
  strncpy(s_artist, d.artist, sizeof(s_artist) - 1); s_artist[sizeof(s_artist) - 1] = 0;
  if (d.jpg) { s_cover = d.jpg; s_cover_len = d.jpg_len; }
  lrc_load_for(path);
  File tf = SD_MMC.open(path);
  Serial.printf("open: size=%u isDir=%d\n", (unsigned)tf.size(), (int)tf.isDirectory());
  tf.seek(0);
  uint8_t hdr[4];
  int hn = tf.read(hdr, 4);
  Serial.printf("head: %02X %02X %02X %02X  (%c%c%c)\n",
              hdr[0], hdr[1], hdr[2], hdr[3],
              isprint(hdr[0])?hdr[0]:'.', isprint(hdr[1])?hdr[1]:'.', isprint(hdr[2])?hdr[2]:'.');
  tf.close();

  bool ok = s_audio.connecttoFS(SD_MMC, path);
  sd_unlock();
  if (ok) { s_idx = idx; s_status = 1; pa_on(true); }
  else    { s_status = 0; pa_on(false); }
  s_meta_ver++;
  Serial.printf("play %d %s ok=%d running=%d\n", idx, path, ok, (int)s_audio.isRunning());
}

static void audio_task(void *) {
  for (;;) {
    Cmd c = s_cmd;
    if (c != C_NONE) {
      s_cmd = C_NONE;
      if (c == C_PLAY)          do_play(s_cmd_arg);
      else if (c == C_NEXT)     do_play(s_idx + 1);
      else if (c == C_PREV) {
        if (s_cur_ms > 3000) { int i = s_idx; s_audio.stopSong(); do_play(i); }
        else do_play(s_idx - 1);
      }
      else if (c == C_TOGGLE) {
        if (s_status == 1)      { s_audio.pauseResume(); s_status = 2; }
        else if (s_status == 2) { s_audio.pauseResume(); s_status = 1; }
      }
      else if (c == C_STOP)     { s_audio.stopSong(); s_status = 0; s_idx = -1; pa_on(false); s_meta_ver++; }
    }
    if (s_status == 1) {
      s_audio.loop();
      if (!s_audio.isRunning()) {
        if (s_mode == 1) do_play(s_idx);
        else do_play(s_idx + 1);
      } else {
        s_cur_ms = s_audio.getAudioCurrentTime() * 1000;
        s_len_ms = s_audio.getAudioFileDuration() * 1000;
      }
    }
    vTaskDelay(2);
  }
}

void audio_engine_init() {
  s_sdMux = xSemaphoreCreateMutex();
  pa_on(false);
  bool ok = false;
  for (int i = 0; i < 3 && !ok; i++) ok = es8311_codec_init();
  Serial.println(ok ? "ES8311 init OK" : "ES8311 NOT FOUND");
  s_audio.setPinout(I2S_BCLK, I2S_WS, I2S_DOUT, I2S_MCLK);
  s_audio.setVolume(21);
  audio_apply_volume();
  xTaskCreatePinnedToCore(audio_task, "audio", 16384, NULL, 2, &s_taskH, 1);
}
void audio_cmd_play(int idx)   { s_cmd_arg = idx; s_cmd = C_PLAY; }
void audio_cmd_toggle()        { s_cmd = C_TOGGLE; }
void audio_cmd_next()          { s_cmd = C_NEXT; }
void audio_cmd_prev()          { s_cmd = C_PREV; }
void audio_cmd_stop()          { s_cmd = C_STOP; }

// ============================================================
// 状态栏
// ============================================================
static lv_obj_t *s_lbl_time, *s_lbl_wifi, *s_lbl_bt, *s_lbl_bat, *s_bar_bat;
static int base_h, base_m, base_s, base_d, base_mon;
static uint32_t boot_ms;
static const char *MON[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};

void clock_now(int &h, int &m, int &d, int &mon) {
  uint32_t el = (millis() - boot_ms) / 1000 + base_s;
  h = (base_h + el / 3600) % 24;
  m = (base_m + (el / 60) % 60) % 60;
  d = base_d; mon = base_mon;
}

static void tick_cb(lv_timer_t *) { statusbar_refresh(); }

void statusbar_init() {
  char tbuf[] = __TIME__;
  char dbuf[] = __DATE__;
  base_h = atoi(strtok(tbuf, ":"));
  base_m = atoi(strtok(NULL, ":"));
  base_s = atoi(strtok(NULL, ":"));
  char mons[4]; int dd, yy;
  sscanf(dbuf, "%s %d %d", mons, &dd, &yy);
  base_d = dd;
  base_mon = 1;
  for (int i = 0; i < 12; i++) if (!strncmp(mons, MON[i], 3)) { base_mon = i + 1; break; }
  boot_ms = millis();

  lv_obj_t *top = lv_layer_top();
  lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *bg = lv_obj_create(top);
  lv_obj_set_size(bg, LCD_W, 30);
  lv_obj_align(bg, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_bg_color(bg, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(bg, LV_OPA_40, 0);
  lv_obj_set_style_border_width(bg, 0, 0);
  lv_obj_set_style_radius(bg, 0, 0);
  lv_obj_clear_flag(bg, LV_OBJ_FLAG_SCROLLABLE);

  s_lbl_time = lv_label_create(bg);
  lv_obj_set_style_text_font(s_lbl_time, F16, 0);
  lv_obj_set_style_text_color(s_lbl_time, lv_color_hex(C_TEXT), 0);
  lv_obj_align(s_lbl_time, LV_ALIGN_LEFT_MID, 6, 0);
  s_lbl_bt = lv_label_create(bg);
  lv_obj_set_style_text_font(s_lbl_bt, F16, 0);
  lv_obj_align(s_lbl_bt, LV_ALIGN_RIGHT_MID, -100, 0);
  s_lbl_wifi = lv_label_create(bg);
  lv_obj_set_style_text_font(s_lbl_wifi, F16, 0);
  lv_obj_align(s_lbl_wifi, LV_ALIGN_RIGHT_MID, -78, 0);
  s_lbl_bat = lv_label_create(bg);
  lv_obj_set_style_text_font(s_lbl_bat, F16, 0);
  lv_obj_set_style_text_color(s_lbl_bat, lv_color_hex(C_TEXT), 0);
  lv_obj_align(s_lbl_bat, LV_ALIGN_RIGHT_MID, -40, 0);
  s_bar_bat = lv_bar_create(bg);
  lv_obj_set_size(s_bar_bat, 26, 10);
  lv_bar_set_range(s_bar_bat, 0, 100);
  lv_obj_align(s_bar_bat, LV_ALIGN_RIGHT_MID, -6, 0);
  lv_timer_create(tick_cb, 1000, NULL);
}

void statusbar_refresh() {
  int h, m, d, mon;
  clock_now(h, m, d, mon);
  lv_label_set_text_fmt(s_lbl_time, "%02d:%02d %02d/%02d", h, m, mon, d);
  bool wifi_on = store_get_bool("wifi_en", false);
  bool bt_on = store_get_bool("ble_en", false);
  lv_label_set_text(s_lbl_wifi, LV_SYMBOL_WIFI);
  lv_obj_set_style_text_color(s_lbl_wifi, lv_color_hex(wifi_on ? C_ACCENT : C_DIM), 0);
  lv_label_set_text(s_lbl_bt, LV_SYMBOL_BLUETOOTH);
  lv_obj_set_style_text_color(s_lbl_bt, lv_color_hex(bt_on ? C_ACCENT : C_DIM), 0);
  int pct = bat_percent();
  if (pct < 0) {
    lv_label_set_text(s_lbl_bat, "USB");
  } else {
    if (bat_charging()) lv_label_set_text_fmt(s_lbl_bat, LV_SYMBOL_CHARGE "%d", pct);
    else                lv_label_set_text_fmt(s_lbl_bat, "%d", pct);
    lv_bar_set_value(s_bar_bat, pct, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_bar_bat, lv_color_hex(0x3A4452), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar_bat, lv_color_hex(pct > 20 ? C_ACCENT : C_WARN), LV_PART_INDICATOR);
  }
}

// ============================================================
// 音乐页 UI
// ============================================================
static std::vector<String> s_tracks;
static bool prov(int idx, char *out, size_t maxLen) {
  if (idx < 0 || idx >= (int)s_tracks.size()) return false;
  strncpy(out, s_tracks[idx].c_str(), maxLen - 1);
  out[maxLen - 1] = 0;
  return true;
}
void ui_music_register() { audio_set_provider(prov, 0); }

static bool ext_ok(const String &n) {
  String l = n; l.toLowerCase();
  return l.endsWith(".mp3") || l.endsWith(".flac") || l.endsWith(".wav") ||
         l.endsWith(".m4a") || l.endsWith(".aac") || l.endsWith(".ogg");
}
static void scan_music() {
  s_tracks.clear();
  sd_lock();
  const char *dirs[] = { "/music", "/" };
  for (int d = 0; d < 2; d++) {
    File root = SD_MMC.open(dirs[d]);
    if (!root || !root.isDirectory()) continue;
    File f;
    while ((f = root.openNextFile())) {
      String name = f.name();
      if (name.startsWith(".") || name.startsWith("._")) continue;
      if (!f.isDirectory() && ext_ok(name)) {
        s_tracks.push_back(String(f.path()));
      }
    }
  }
  sd_unlock();
  std::sort(s_tracks.begin(), s_tracks.end(), [](const String &a, const String &b) {
    String x = a, y = b; x.toLowerCase(); y.toLowerCase();
    return x < y;
  });
  audio_set_playlist_size(s_tracks.size());
}

void ui_music_build_list(lv_obj_t *scr) {
  scan_music();
  lv_obj_t *t = lv_label_create(scr);
  lv_label_set_text_fmt(t, "音乐 (%d)", (int)s_tracks.size());
  lv_obj_set_style_text_font(t, F20, 0);
  lv_obj_set_style_text_color(t, lv_color_hex(C_TEXT), 0);
  lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 40);
  lv_obj_t *bk = lv_button_create(scr);
  lv_obj_set_size(bk, 34, 34);
  lv_obj_align(bk, LV_ALIGN_TOP_LEFT, 8, 36);
  lv_obj_set_style_bg_color(bk, lv_color_hex(C_CARD), 0);
  lv_obj_set_style_radius(bk, 17, 0);
  lv_obj_set_style_border_width(bk, 0, 0);
  lv_obj_add_event_cb(bk, [](lv_event_t *) { page_pop(); }, LV_EVENT_CLICKED, NULL);
  lv_obj_t *ic = lv_label_create(bk);
  lv_label_set_text(ic, LV_SYMBOL_LEFT);
  lv_obj_center(ic);

  lv_obj_t *list = lv_obj_create(scr);
  lv_obj_set_size(list, 228, 168);
  lv_obj_align(list, LV_ALIGN_BOTTOM_MID, 0, -6);
  lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(list, 0, 0);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(list, 4, 0);
  lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);

  int cur = audio_index();
  for (int i = 0; i < (int)s_tracks.size(); i++) {
    lv_obj_t *row = lv_obj_create(list);
    lv_obj_set_size(row, 214, 38);
    lv_obj_set_style_bg_color(row, lv_color_hex(i == cur ? 0x2A4A5A : C_CARD), 0);
    lv_obj_set_style_radius(row, 8, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_left(row, 8, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *lb = lv_label_create(row);
    String nm = s_tracks[i].substring(s_tracks[i].lastIndexOf('/') + 1);
    lv_label_set_text_fmt(lb, "%s%02d. %s", i == cur ? LV_SYMBOL_PLAY " " : "", i + 1, nm.c_str());
    lv_obj_set_style_text_font(lb, F16, 0);
    lv_obj_set_style_text_color(lb, lv_color_hex(i == cur ? C_ACCENT : C_TEXT), 0);
    lv_label_set_long_mode(lb, LV_LABEL_LONG_DOT);
    lv_obj_set_width(lb, 196);
    lv_obj_center(lb);
    lv_obj_add_event_cb(row, [](lv_event_t *e) {
      int idx = (int)(intptr_t)lv_event_get_user_data(e);
      audio_cmd_play(idx);
      page_open(PAGE_MUSIC_PLAYER);
    }, LV_EVENT_CLICKED, (void *)(intptr_t)i);
  }
  if (s_tracks.empty()) {
    lv_obj_t *e = lv_label_create(list);
    lv_label_set_text(e, "SD卡/music目录没有音频文件");
    lv_obj_set_style_text_font(e, F16, 0);
    lv_obj_set_style_text_color(e, lv_color_hex(C_DIM), 0);
  }
}

// ---- 播放器页 (封面做全屏背景 + 半透明信息层) ----
static lv_obj_t *s_pscr = NULL, *s_img, *s_tlbl, *s_lrc1, *s_lrc2,
                *s_bar, *s_tcur, *s_tlen, *s_playic, *s_modeic;
static lv_timer_t *s_tmr = NULL;
static uint32_t s_seen_meta = 0, s_seen_cover = 0;
static int s_lrc_idx = -2;

static void fmt_ms(char *buf, int ms) { snprintf(buf, 8, "%d:%02d", ms / 60000, (ms / 1000) % 60); }

static void player_timer(lv_timer_t *t) {
  if (!s_pscr) { lv_timer_del(t); s_tmr = NULL; return; }
  if (audio_meta_ver() != s_seen_meta) {
    s_seen_meta = audio_meta_ver();
    char line[200];
    snprintf(line, sizeof(line), "%s - %s", audio_title(), audio_artist());
    lv_label_set_text(s_tlbl, line);
  }
  lv_label_set_text(s_playic, audio_status_raw() == 1 ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
  int cur = audio_cur_ms(), len = audio_len_ms();
  if (len > 0) { lv_bar_set_range(s_bar, 0, len); lv_bar_set_value(s_bar, cur, LV_ANIM_OFF); }
  char a[8], b[8];
  fmt_ms(a, cur); fmt_ms(b, len);
  lv_label_set_text(s_tcur, a);
  lv_label_set_text(s_tlen, b);

  size_t clen; uint32_t gen;
  const uint8_t *cov = audio_cover(clen, gen);
  if (cov && gen != s_seen_cover) {
    uint8_t *tmp = (uint8_t *)heap_caps_malloc(clen, MALLOC_CAP_SPIRAM);
    if (tmp) {
      memcpy(tmp, cov, clen);
      uint32_t g2; size_t l2;
      audio_cover(l2, g2);
      if (g2 == gen) {
        lv_image_dsc_t *dsc = jpg_to_lv_image(tmp, clen);
        if (dsc) {
          lv_image_set_src(s_img, dsc);
          lv_obj_clear_flag(s_img, LV_OBJ_FLAG_HIDDEN);
        }
        s_seen_cover = gen;
      }
      heap_caps_free(tmp);
    }
  }

  int li = lrc_index_for(cur);
  if (li != s_lrc_idx) {
    s_lrc_idx = li;
    const LrcLine *L1 = lrc_at(li);
    const LrcLine *L2 = lrc_at(li + 1);
    lv_label_set_text(s_lrc1, L1 ? L1->text : "");
    lv_label_set_text(s_lrc2, L2 ? L2->text : "");
    lv_obj_set_style_opa(s_lrc1, LV_OPA_TRANSP, 0);
    lv_anim_t fa;
    lv_anim_init(&fa);
    lv_anim_set_var(&fa, s_lrc1);
    lv_anim_set_exec_cb(&fa, [](void *var, int32_t v) {
      lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
    });
    lv_anim_set_values(&fa, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_time(&fa, 250);
    lv_anim_start(&fa);
  }
}

static void btn_play_cb(lv_event_t *) { audio_cmd_toggle(); }
static void btn_next_cb(lv_event_t *) { audio_cmd_next(); s_lrc_idx = -2; }
static void btn_prev_cb(lv_event_t *) { audio_cmd_prev(); s_lrc_idx = -2; }
static void btn_mode_cb(lv_event_t *) {
  audio_cycle_mode();
  lv_label_set_text(s_modeic, audio_mode_raw() == 1 ? "单曲" : "循环");
}
static void player_del_cb(lv_event_t *) { s_pscr = NULL; }

void ui_music_build_player(lv_obj_t *scr) {
  s_pscr = scr;
  s_seen_meta = 0; s_seen_cover = 0; s_lrc_idx = -2;
  lv_obj_add_event_cb(scr, player_del_cb, LV_EVENT_DELETE, NULL);

  s_img = lv_image_create(scr);
  lv_obj_set_size(s_img, 240, 240);
  lv_obj_align(s_img, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_add_flag(s_img, LV_OBJ_FLAG_HIDDEN);

  lv_obj_t *bk = lv_button_create(scr);
  lv_obj_set_size(bk, 34, 34);
  lv_obj_align(bk, LV_ALIGN_TOP_LEFT, 8, 36);
  lv_obj_set_style_bg_color(bk, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(bk, LV_OPA_60, 0);
  lv_obj_set_style_radius(bk, 17, 0);
  lv_obj_set_style_border_width(bk, 0, 0);
  lv_obj_add_event_cb(bk, [](lv_event_t *) { page_pop(); }, LV_EVENT_CLICKED, NULL);
  lv_obj_t *ic = lv_label_create(bk);
  lv_label_set_text(ic, LV_SYMBOL_LEFT);
  lv_obj_center(ic);

  s_tlbl = lv_label_create(scr);
  lv_obj_set_width(s_tlbl, 228);
  lv_label_set_long_mode(s_tlbl, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_font(s_tlbl, F16, 0);
  lv_obj_set_style_text_color(s_tlbl, lv_color_hex(C_TEXT), 0);
  lv_obj_set_style_bg_color(s_tlbl, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(s_tlbl, LV_OPA_50, 0);
  lv_obj_set_style_pad_hor(s_tlbl, 6, 0);
  lv_obj_set_style_radius(s_tlbl, 6, 0);
  lv_obj_align(s_tlbl, LV_ALIGN_TOP_MID, 0, 78);

  s_lrc1 = lv_label_create(scr);
  lv_obj_set_width(s_lrc1, 228);
  lv_label_set_long_mode(s_lrc1, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_font(s_lrc1, F16, 0);
  lv_obj_set_style_text_color(s_lrc1, lv_color_hex(C_TEXT), 0);
  lv_obj_set_style_bg_color(s_lrc1, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(s_lrc1, LV_OPA_40, 0);
  lv_obj_set_style_pad_hor(s_lrc1, 6, 0);
  lv_obj_set_style_radius(s_lrc1, 6, 0);
  lv_obj_align(s_lrc1, LV_ALIGN_TOP_MID, 0, 108);
  s_lrc2 = lv_label_create(scr);
  lv_obj_set_width(s_lrc2, 228);
  lv_label_set_long_mode(s_lrc2, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_font(s_lrc2, F16, 0);
  lv_obj_set_style_text_color(s_lrc2, lv_color_hex(C_DIM), 0);
  lv_obj_align(s_lrc2, LV_ALIGN_TOP_MID, 0, 130);

  s_bar = lv_bar_create(scr);
  lv_obj_set_size(s_bar, 210, 6);
  lv_obj_align(s_bar, LV_ALIGN_TOP_MID, 0, 152);
  lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x3A4452), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(s_bar, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
  s_tcur = lv_label_create(scr);
  lv_obj_set_style_text_font(s_tcur, F16, 0);
  lv_obj_set_style_text_color(s_tcur, lv_color_hex(C_TEXT), 0);
  lv_obj_align(s_tcur, LV_ALIGN_TOP_LEFT, 16, 160);
  s_tlen = lv_label_create(scr);
  lv_obj_set_style_text_font(s_tlen, F16, 0);
  lv_obj_set_style_text_color(s_tlen, lv_color_hex(C_TEXT), 0);
  lv_obj_align(s_tlen, LV_ALIGN_TOP_RIGHT, -16, 160);

  lv_obj_t *row = lv_obj_create(scr);
  lv_obj_set_size(row, 228, 48);
  lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -4);
  lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(row, 0, 0);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

  auto mkbtn = [&](const char *sym, lv_event_cb_t cb, bool big) {
    lv_obj_t *b = lv_button_create(row);
    lv_obj_set_size(b, 46, 42);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_60, 0);
    lv_obj_set_style_radius(b, 21, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, sym);
    lv_obj_set_style_text_font(l, big ? F20 : F16, 0);
    lv_obj_center(l);
    return b;
  };
  lv_obj_t *bm = mkbtn("", btn_mode_cb, false);
  s_modeic = lv_obj_get_child(bm, 0);
  lv_label_set_text(s_modeic, audio_mode_raw() == 1 ? "单曲" : "循环");
  mkbtn(LV_SYMBOL_PREV, btn_prev_cb, true);
  lv_obj_t *bp = mkbtn(LV_SYMBOL_PLAY, btn_play_cb, true);
  s_playic = lv_obj_get_child(bp, 0);
  mkbtn(LV_SYMBOL_NEXT, btn_next_cb, true);

  s_tmr = lv_timer_create(player_timer, 250, NULL);
}

// ============================================================
// 页面框架
// ============================================================
static lv_obj_t *s_stack[8];
static int s_top = -1;

static lv_obj_t *mk_screen() {
  lv_obj_t *scr = lv_obj_create(NULL);
  lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
  lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
  return scr;
}
static lv_obj_t *mk_title(lv_obj_t *scr, const char *txt) {
  lv_obj_t *l = lv_label_create(scr);
  lv_label_set_text(l, txt);
  lv_obj_set_style_text_font(l, F20, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
  lv_obj_align(l, LV_ALIGN_TOP_MID, 0, 40);
  return l;
}
static lv_obj_t *mk_back(lv_obj_t *scr) {
  lv_obj_t *b = lv_button_create(scr);
  lv_obj_set_size(b, 34, 34);
  lv_obj_align(b, LV_ALIGN_TOP_LEFT, 8, 36);
  lv_obj_set_style_bg_color(b, lv_color_hex(C_CARD), 0);
  lv_obj_set_style_radius(b, 17, 0);
  lv_obj_set_style_border_width(b, 0, 0);
  lv_obj_add_event_cb(b, [](lv_event_t *) { page_pop(); }, LV_EVENT_CLICKED, NULL);
  lv_obj_t *ic = lv_label_create(b);
  lv_label_set_text(ic, LV_SYMBOL_LEFT);
  lv_obj_set_style_text_font(ic, F16, 0);
  lv_obj_center(ic);
  return b;
}
static lv_obj_t *mk_row(lv_obj_t *parent, int y, const char *name) {
  lv_obj_t *row = lv_obj_create(parent);
  lv_obj_set_size(row, 224, 44);
  lv_obj_align(row, LV_ALIGN_TOP_MID, 0, y);
  lv_obj_set_style_bg_color(row, lv_color_hex(C_CARD), 0);
  lv_obj_set_style_radius(row, 10, 0);
  lv_obj_set_style_border_width(row, 0, 0);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t *l = lv_label_create(row);
  lv_label_set_text(l, name);
  lv_obj_set_style_text_font(l, F16, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
  lv_obj_align(l, LV_ALIGN_LEFT_MID, 10, 0);
  return row;
}

static void build_home(lv_obj_t *scr) {
  int h, m, d, mon;
  clock_now(h, m, d, mon);
  lv_obj_t *clock = lv_label_create(scr);
  lv_label_set_text_fmt(clock, "%02d:%02d", h, m);
  lv_obj_set_style_text_font(clock, F28, 0);
  lv_obj_set_style_text_color(clock, lv_color_hex(C_TEXT), 0);
  lv_obj_align(clock, LV_ALIGN_TOP_MID, 0, 44);
  lv_obj_add_event_cb(scr, [](lv_event_t *e) {
    int h, m, d, mon; clock_now(h, m, d, mon);
    lv_obj_t *user = (lv_obj_t *)lv_event_get_user_data(e);
    if (user && lv_obj_is_valid(user))
      lv_label_set_text_fmt(user, "%02d:%02d", h, m);
  }, LV_EVENT_SCREEN_LOADED, clock);

  static const char *names[4] = {"音乐", "书籍", "设置", "关于"};
  static const char *icons[4] = {LV_SYMBOL_AUDIO, LV_SYMBOL_LIST, LV_SYMBOL_SETTINGS, LV_SYMBOL_FILE};
  for (int i = 0; i < 4; i++) {
    lv_obj_t *b = lv_button_create(scr);
    lv_obj_set_size(b, 108, 66);
    lv_obj_align(b, LV_ALIGN_TOP_LEFT, 12 + (i % 2) * 116, 96 + (i / 2) * 72);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *ic = lv_label_create(b);
    lv_label_set_text(ic, icons[i]);
    lv_obj_set_style_text_font(ic, F20, 0);
    lv_obj_set_style_text_color(ic, lv_color_hex(C_ACCENT), 0);
    lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_t *nm = lv_label_create(b);
    lv_label_set_text(nm, names[i]);
    lv_obj_set_style_text_font(nm, F16, 0);
    lv_obj_align(nm, LV_ALIGN_BOTTOM_MID, 0, -6);
    if (i == 0) lv_obj_add_event_cb(b, [](lv_event_t *) { page_open(PAGE_MUSIC_LIST); }, LV_EVENT_CLICKED, NULL);
    else if (i == 2) lv_obj_add_event_cb(b, [](lv_event_t *) { page_open(PAGE_SETTINGS); }, LV_EVENT_CLICKED, NULL);
    else if (i == 3) lv_obj_add_event_cb(b, [](lv_event_t *) { page_open(PAGE_ABOUT); }, LV_EVENT_CLICKED, NULL);
    else lv_obj_add_event_cb(b, [](lv_event_t *) { toast_show("电子书将在后续版本解锁", 2000); }, LV_EVENT_CLICKED, NULL);
  }
  lv_obj_t *tip = lv_label_create(scr);
  lv_label_set_text(tip, g_font_ok ? "长按电源键=超级省电" : "SD卡缺少字体/fonts/osfont.ttf");
  lv_obj_set_style_text_font(tip, F16, 0);
  lv_obj_set_style_text_color(tip, lv_color_hex(C_DIM), 0);
  lv_obj_align(tip, LV_ALIGN_BOTTOM_MID, 0, -8);
}

static void slider_cb(lv_event_t *e) {
  int v = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
  backlight_set(v);
  store_set_u8("brightness", v);
  lv_obj_t *val = (lv_obj_t *)lv_event_get_user_data(e);
  if (val && lv_obj_is_valid(val)) lv_label_set_text_fmt(val, "%d", v);
}
static void wifi_cb(lv_event_t *e) {
  bool on = lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED);
  store_set_bool("wifi_en", on);
  if (on) { WiFi.mode(WIFI_STA); toast_show("Wi-Fi 已开启", 2000); }
  else    { WiFi.mode(WIFI_OFF); toast_show("Wi-Fi 已关闭", 2000); }
}
static void ble_cb(lv_event_t *e) {
  bool on = lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED);
  store_set_bool("ble_en", on);
  if (on) { btStart(); toast_show("蓝牙 BLE 已开启", 2000); }
  else    { if (btStarted()) btStop(); toast_show("蓝牙已关闭", 2000); }
}
static void deep_sleep_cb(lv_event_t *) {
  confirm_dialog("深度睡眠", "将停止所有功能, 进入最低功耗。\n唤醒: 按BOOT键(等于重启)。\n确认进入?", power_enter_deep_sleep);
}
static void factory_ok() { store_factory(); ESP.restart(); }
static void factory_cb(lv_event_t *) {
  confirm_dialog("恢复默认", "将清除全部设置并重启,\n确认继续?", factory_ok);
}

static void build_settings(lv_obj_t *scr) {
  mk_title(scr, "设置");
  mk_back(scr);
  lv_obj_t *row = mk_row(scr, 84, "亮度");
  lv_obj_t *sl = lv_slider_create(row);
  lv_obj_set_size(sl, 110, 10);
  lv_slider_set_range(sl, 5, 100);
  lv_slider_set_value(sl, store_get_u8("brightness", 80), LV_ANIM_OFF);
  lv_obj_align(sl, LV_ALIGN_RIGHT_MID, -36, 0);
  lv_obj_t *val = lv_label_create(row);
  lv_label_set_text_fmt(val, "%d", store_get_u8("brightness", 80));
  lv_obj_set_style_text_font(val, F16, 0);
  lv_obj_align(val, LV_ALIGN_RIGHT_MID, -8, 0);
  lv_obj_add_event_cb(sl, slider_cb, LV_EVENT_VALUE_CHANGED, val);

  lv_obj_t *rw = mk_row(scr, 132, "Wi-Fi");
  lv_obj_t *sw = lv_switch_create(rw);
  lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -8, 0);
  if (store_get_bool("wifi_en", false)) lv_obj_add_state(sw, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sw, wifi_cb, LV_EVENT_VALUE_CHANGED, NULL);

  lv_obj_t *rb = mk_row(scr, 180, "蓝牙 (BLE)");
  lv_obj_t *sb = lv_switch_create(rb);
  lv_obj_align(sb, LV_ALIGN_RIGHT_MID, -8, 0);
  if (store_get_bool("ble_en", false)) lv_obj_add_state(sb, LV_STATE_CHECKED);
  lv_obj_add_event_cb(sb, ble_cb, LV_EVENT_VALUE_CHANGED, NULL);

  lv_obj_t *bd = lv_button_create(scr);
  lv_obj_set_size(bd, 224, 40);
  lv_obj_align(bd, LV_ALIGN_TOP_MID, 0, 236);
  lv_obj_set_style_bg_color(bd, lv_color_hex(0x8A5A32), 0);
  lv_obj_add_event_cb(bd, deep_sleep_cb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *ld = lv_label_create(bd);
  lv_label_set_text(ld, LV_SYMBOL_POWER " 进入深度睡眠");
  lv_obj_set_style_text_font(ld, F16, 0);
  lv_obj_center(ld);

  lv_obj_t *bf = lv_button_create(scr);
  lv_obj_set_size(bf, 224, 40);
  lv_obj_align(bf, LV_ALIGN_TOP_MID, 0, 284);
  lv_obj_set_style_bg_color(bf, lv_color_hex(0x4A3238), 0);
  lv_obj_add_event_cb(bf, factory_cb, LV_EVENT_CLICKED, NULL);
  lv_obj_t *lf = lv_label_create(bf);
  lv_label_set_text(lf, "恢复默认设置");
  lv_obj_set_style_text_font(lf, F16, 0);
  lv_obj_center(lf);
}

static lv_obj_t *s_about_lbl = NULL;
static void about_tick(lv_timer_t *) {
  if (s_about_lbl && lv_obj_is_valid(s_about_lbl)) {
    int mv = bat_voltage_mv(), pct = bat_percent();
    uint32_t free_ps = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
    lv_label_set_text_fmt(s_about_lbl,
      "电池: %s  PSRAM: %uKB  电量: %d%%",
      mv ? "在线" : "USB/无电池", (unsigned)free_ps, pct < 0 ? 0 : pct);
  }
}
static void about_del_cb(lv_event_t *) { s_about_lbl = NULL; }
static void build_about(lv_obj_t *scr) {
  lv_obj_add_event_cb(scr, about_del_cb, LV_EVENT_DELETE, NULL);
  mk_title(scr, "关于设备");
  mk_back(scr);
  lv_obj_t *info = lv_label_create(scr);
  lv_label_set_text(info,
    "设备: ESP32-S3-Touch-LCD-1.54\n"
    "SKU: 33869 (触摸+电池版)\n"
    "固件: OS " FW_VERSION "\n"
    "芯片: ESP32-S3R8 @240MHz\n"
    "Flash: 16MB / PSRAM: 8MB");
  lv_obj_set_style_text_font(info, F16, 0);
  lv_obj_set_style_text_color(info, lv_color_hex(C_TEXT), 0);
  lv_obj_set_style_text_line_space(info, 4, 0);
  lv_obj_align(info, LV_ALIGN_TOP_MID, 0, 80);
  s_about_lbl = lv_label_create(scr);
  lv_obj_set_style_text_font(s_about_lbl, F16, 0);
  lv_obj_set_style_text_color(s_about_lbl, lv_color_hex(C_DIM), 0);
  lv_obj_align(s_about_lbl, LV_ALIGN_BOTTOM_MID, 0, -12);
  lv_timer_create(about_tick, 1000, NULL);
}

static void build_page(int id, lv_obj_t *scr) {
  switch (id) {
    case PAGE_HOME:         build_home(scr); break;
    case PAGE_SETTINGS:     build_settings(scr); break;
    case PAGE_ABOUT:        build_about(scr); break;
    case PAGE_MUSIC_LIST:   ui_music_build_list(scr); break;
    case PAGE_MUSIC_PLAYER: ui_music_build_player(scr); break;
  }
}

void pages_init() {
  s_top = 0;
  s_stack[0] = mk_screen();
  build_page(PAGE_HOME, s_stack[0]);
  lv_screen_load_anim(s_stack[0], LV_SCREEN_LOAD_ANIM_FADE_IN, 500, 100, false);
}
void page_open(int id) {
  if (s_top >= 7) return;
  lv_obj_t *scr = mk_screen();
  build_page(id, scr);
  s_stack[++s_top] = scr;
  lv_screen_load_anim(scr, id == PAGE_ABOUT ? LV_SCREEN_LOAD_ANIM_OVER_TOP : LV_SCREEN_LOAD_ANIM_MOVE_LEFT, 250, 0, false);
}
void page_pop() {
  if (s_top <= 0) return;
  s_top--;
  lv_screen_load_anim(s_stack[s_top], LV_SCREEN_LOAD_ANIM_MOVE_RIGHT, 250, 0, true);
}

// ============================================================
// 电源状态机
// ============================================================
static uint8_t s_st = 0; // 0=亮屏 1=熄屏(播放继续) 2=超级省电

bool power_ui_active() { return s_st == 0; }

static void apply_radio(bool on) {
  if (on) {
    if (store_get_bool("wifi_en", false)) WiFi.mode(WIFI_STA);
    if (store_get_bool("ble_en", false) && !btStarted()) btStart();
  } else {
    WiFi.mode(WIFI_OFF);
    if (btStarted()) btStop();
  }
}
static void fade_bl(int from, int to) {
  int step = (to > from) ? 10 : -10;
  for (int v = from; v != to; v += step) {
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    backlight_set(v);
    delay(12);
  }
  backlight_set(to);
}

static void enter_screen_off() {
  s_st = 1;
  g_ui_ready = false;
  dialog_close();
  fade_bl(backlight_get(), 0);
  Serial.println("== 熄屏 (音乐继续) ==");
}
static void enter_super_save() {
  s_st = 2;
  g_ui_ready = false;
  dialog_close();
  fade_bl(backlight_get(), 0);
  audio_cmd_stop();
  apply_radio(false);
  setCpuFrequencyMhz(80);
  Serial.println("== 超级省电 ==");
}
static void wake() {
  if (s_st == 2) {
    setCpuFrequencyMhz(240);
    apply_radio(true);
    toast_show("已退出超级省电", 1500);
  }
  fade_bl(0, store_get_u8("brightness", 80));
  s_st = 0;
  g_ui_ready = true;
}

void power_enter_deep_sleep() {
  Serial.println("== 深度睡眠 ==");
  lv_obj_t *scr = lv_obj_create(NULL);
  lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
  lv_obj_t *l = lv_label_create(scr);
  lv_label_set_text(l, "正在进入深度睡眠\n唤醒请按 BOOT 键");
  lv_obj_set_style_text_font(l, F20, 0);
  lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
  lv_obj_center(l);
  lv_screen_load_anim(scr, LV_SCREEN_LOAD_ANIM_FADE_IN, 300, 0, false);
  delay(500);
  fade_bl(backlight_get(), 0);
  audio_cmd_stop();
  WiFi.mode(WIFI_OFF);
  if (btStarted()) btStop();
  esp_sleep_enable_ext0_wakeup((gpio_num_t)KEY_BOOT, 0);
  delay(100);
  esp_deep_sleep_start();
}

void handle_key(KeyEvent ev) {
  if (ev == KEY_EV_VOLP || ev == KEY_EV_VOLM) {
    int vol = store_get_u8("volume", 60);
    vol += (ev == KEY_EV_VOLP) ? 10 : -10;
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    store_set_u8("volume", vol);
    audio_apply_volume();
    if (s_st == 0) toast_volume(vol);
    return;
  }
  if (ev == KEY_EV_PWR_SHORT) {
    if (s_st == 0) enter_screen_off();
    else wake();
    return;
  }
  if (ev == KEY_EV_PWR_LONG) {
    if (s_st == 0) enter_super_save();
    else {
      wake();
      confirm_dialog("深度睡眠", "将停止所有功能, 进入最低功耗。\n唤醒: 按BOOT键(等于重启)。\n确认进入?", power_enter_deep_sleep);
    }
    return;
  }
}

void power_state_init() {
  g_ui_ready = true;
  backlight_set(store_get_u8("brightness", 80));
  apply_radio(true);
}
void power_state_loop() {
  keys_poll();
  int k;
  while ((k = keys_pop()) != 0) handle_key((KeyEvent)k);
  if (g_ui_ready) lv_timer_handler();
}

// ============================================================
// 主入口
// ============================================================
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== OS " FW_VERSION " boot ===");
  Serial.printf("PSRAM free: %u KB\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
  store_init();
  power_hal_init();
  keys_init();
  display_init();
  touch_init();
  font_mgr_init();
  audio_engine_init();
  statusbar_init();
  pages_init();
  ui_music_register();
  power_state_init();
  statusbar_refresh();
  if (esp_reset_reason() == ESP_RST_DEEPSLEEP) toast_show("已从深度睡眠唤醒(系统重启)", 3000);
  else toast_show("OS " FW_VERSION " 就绪", 2500);
  Serial.println("setup done");
}

void loop() {
  power_state_loop();
}
