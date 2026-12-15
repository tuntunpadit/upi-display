// ============================================================================
//  SMART UPI QR DISPLAY  -  ESP32 + 2.8" ILI9341 SPI TFT + Bluetooth LE
//  Firmware version 1.0.0
// ============================================================================
//
//  WHAT IT DOES
//  ------------
//  Screen has 3 sections (as per the problem statement):
//      TOP    : 1 or 2 rows of text            (shop name)
//      MIDDLE : UPI payment QR code            (biggest part of the screen)
//      BOTTOM : 1 row of numbers               (amount, or mobile no. when idle)
//
//  The owner's phone (web page over Bluetooth LE) sends the amount. The ESP32
//  rebuilds the UPI QR instantly, so when a customer scans it their UPI app
//  opens with the amount already filled in.
//
//  UPI ID, payee name, top text and bottom number can be changed from the
//  phone. They are saved in the ESP32 flash (NVS), so NO re-flashing is needed.
//
//  SECURITY
//  --------
//  1. Bluetooth pairing needs a 6-digit code that is shown ONLY on this screen,
//     and ONLY after the BOOT button is held for 3 seconds.
//     (LE Secure Connections + MITM protection + bonding)
//  2. Commands are accepted only over an encrypted link from a paired phone.
//     Any other phone is disconnected automatically.
//  3. Changing UPI ID / name / texts needs the owner's ADMIN PIN.
//     PIN is stored as a salted SHA-256 hash, never as plain text.
//     5 wrong PINs -> admin commands locked for 10 minutes.
//
//  BOOT BUTTON (GPIO0)
//  -------------------
//     Hold 3 s   -> pairing mode for 60 s (to pair the owner's phone)
//     Hold 10 s  -> factory reset (erases settings, PIN and paired phones)
//     Short press while in pairing mode -> cancel pairing
//

//-------------------TFT display connections----------------- (ESP32 DevKit V1 / WROOM-32  <->  2.4" ILI9341 SPI TFT)
    
//
//    TFT pin          	  ESP32 pin	        Purpose
   
//    TFT VCC	              3V3	            Display power
//    TFT GND	              GND	            Common ground
//    TFT CS	              GPIO 5	        TFT chip select
//    TFT RESET / RST	      GPIO 33	        Display reset
//    TFT DC / RS	          GPIO 25	        Data / command selection
//    TFT SDI / MOSI	      GPIO 23	        SPI data from ESP32
//    TFT SCK / CLK	        GPIO 18	        SPI clock
//    TFT SDO / MISO	      GPIO 19	        SPI data to ESP32
//    TFT LED	              3V3	            Backlight power


//----------Touchscreen connections--------

//   Touch    pin	ESP32     pin	Purpose
  
//   T_CLK	  GPIO 18	       SPI clock
//   T_CS	    GPIO 27	       Touch chip select
//   T_DIN	  GPIO 23	       SPI data from ESP32
//   T_DO 	  GPIO 19	       SPI data to ESP32 
//   T_IRQ	  GPIO 34	       Touch interrupt



//  COMMANDS  (same over Bluetooth and USB Serial @115200, one per line)
//  ------------------------------------------------------------------
//     Anyone paired (cashier):
//        AMT=150.00     set amount (AMT=0 or CLR clears it)
//        NOTE=Bill123   note shown in customer's UPI app
//        GET            read all settings
//        HELP           list commands
//     Owner (needs LOGIN=<pin> first):
//        SETPIN=1234    first time: create PIN. later: change PIN (after login)
//        LOGIN=1234     unlock admin commands      LOGOUT   lock again
//        UPI=shop@ybl   NAME=Shop Name   TOP1=...   TOP2=...   BOT=9876543210
//        TIMEOUT=3      auto-clear amount after N minutes (0 = never)
//        UNPAIR         forget all paired phones
// ============================================================================

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <Preferences.h>        // NVS flash storage (built into ESP32 core)
#include <qrcode.h>             // Espressif QR encoder (built into ESP32 core 3.x)
#include <mbedtls/sha256.h>     // SHA-256 for the PIN hash (built into ESP32 core)
#include <esp_random.h>
#include <esp_mac.h>
#include <XPT2046_Touchscreen.h> // for screen touch

// ============================== BUILD OPTIONS ================================
#define ENABLE_BLE          1   // 1 = real hardware. Set 0 for Wokwi (no Bluetooth there)
#define ENABLE_SERIAL_CMDS  1   // 1 = also accept commands from the Serial Monitor

#if ENABLE_BLE
#include <NimBLEDevice.h>
#endif

#define FW_VERSION  "1.0.1"

// --------------------------------TFT Pins-----------------------------------
#define TFT_CS    5
#define TFT_DC    25
#define TFT_RST   33
// TFT LED is connected directly to 3V3; no GPIO/MOSFET backlight control.
#define BTN_PIN    0
// -------------------------------Touchscreen pins----------------------------------
#define TOUCH_CS  27
#define TOUCH_IRQ 34            // #define TOUCH_IRQ 34 is Touchscreen interrupt pin
                                                                                                // SCK=18, MOSI=23, MISO=19 are the ESP32 default hardware SPI pins

XPT2046_Touchscreen ts(TOUCH_CS, TOUCH_IRQ);

#define TFT_SPI_HZ 27000000UL   // lower to 20000000 if the screen shows noise

// ============================ FACTORY DEFAULTS ===============================
// Used until the owner changes them from the phone (and after a factory reset).
// For production units set DEF_UPI to "" so a new device asks for setup.
#define DEF_UPI      "tuntun.padit@ibl"
#define DEF_NAME     "Tuntun Padit"
#define DEF_TOP1     "TUNTUN PADIT"
#define DEF_TOP2     ""
#define DEF_BOTTOM   "9579659038"
#define DEF_CLEARMIN 3          // minutes

#define BLE_NAME_PREFIX "UPI-QR-"   // + last 4 hex digits of MAC, e.g. UPI-QR-1A2B

// Custom BLE service / characteristic UUIDs (the web page uses the same ones)
#define SVC_UUID    "6b1c0001-5a3e-4c2b-9f1d-8e7a2c4b6d10"
#define CMD_UUID    "6b1c0002-5a3e-4c2b-9f1d-8e7a2c4b6d10"   // phone -> ESP (write)
#define STATUS_UUID "6b1c0003-5a3e-4c2b-9f1d-8e7a2c4b6d10"   // ESP -> phone (notify)

// ================================= LIMITS ====================================
#define MAX_AMOUNT_PAISE  10000000UL          // Rs 1,00,000.00
#define CMD_MAX_LEN       120                 // longest command line
#define PIN_MAX_TRIES     5
#define PIN_LOCK_MS       (10UL * 60UL * 1000UL)
#define ADMIN_IDLE_MS     (10UL * 60UL * 1000UL)   // auto logout after 10 min idle
#define PIN_HASH_ROUNDS   1000                // slows down PIN guessing
#define PAIR_WINDOW_MS    60000UL
#define HOLD_PAIR_MS      3000UL
#define HOLD_RESET_MS     10000UL
#define SECURE_GUARD_MS   10000UL             // unpaired link is dropped after this

// ============================== SCREEN LAYOUT ================================
// Portrate 240 * 320
#define SCR_W   240
#define SCR_H   320
#define TOP_H    52
#define BOT_H    48
#define MID_Y   TOP_H
#define MID_H   (SCR_H - TOP_H - BOT_H)       // 220 px for the QR
#define BOT_Y   (SCR_H - BOT_H)
#define QR_QUIET 3                            // white border (in QR modules)

constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
const uint16_t C_TOP_BG = rgb565(0, 56, 150);
const uint16_t C_TOP_FG = rgb565(255, 255, 255);
const uint16_t C_MID_BG = rgb565(255, 255, 255);
const uint16_t C_QR     = rgb565(0, 0, 0);
const uint16_t C_TEXT   = rgb565(30, 30, 30);
const uint16_t C_BOT_BG = rgb565(28, 28, 28);
const uint16_t C_BOT_FG = rgb565(230, 230, 230);
const uint16_t C_AMOUNT = rgb565(255, 214, 0);
const uint16_t C_OK     = rgb565(0, 170, 80);
const uint16_t C_WARN   = rgb565(255, 140, 0);
const uint16_t C_ERR    = rgb565(220, 30, 30);

// ================================ TYPES ======================================
enum CmdSource : uint8_t { SRC_SERIAL = 0, SRC_BLE = 1, SRC_COUNT };

// Settings saved in flash (NVS)
struct Settings {
  char    upi[51];
  char    name[41];
  char    top1[21];
  char    top2[21];
  char    bottom[21];
  uint8_t clearMin;
  bool    pinSet;
  uint8_t pinSalt[16];
  uint8_t pinHash[32];
};

// Admin login state, one per command source
struct Session {
  bool     admin;
  uint32_t connId;      // BLE connection the login belongs to
  uint32_t lastActive;
};

// Command message passed from the BLE task to loop()
struct CmdMsg {
  uint8_t src;
  char    text[CMD_MAX_LEN + 1];
};

// ================================ GLOBALS ====================================
Adafruit_ILI9341 tft(TFT_CS, TFT_DC, TFT_RST);



Preferences      prefs;
Settings         cfg;
Session          sessions[SRC_COUNT];
QueueHandle_t    cmdQueue;

uint32_t amountPaise = 0;          // 0 = no amount -> plain QR
uint32_t amountSetAt = 0;
char     note[26]    = "";

uint8_t  pinFails    = 0;
uint32_t pinLockUntil = 0;

volatile bool pairingMode = false;  // read by the BLE task too
uint32_t pairingUntil = 0;
uint32_t pairPasskey  = 0;          // 0 = not generated yet

char     deviceName[20] = "UPI-QR";

// Screen redraw flags (drawing happens only in loop())
bool needTop = true, needDot = false, needMid = true, needBottom = true, needCountdown = false;

// Notice shown in the bottom bar ("UPI UPDATED", button hints ...)
bool     noticeActive = false;
uint32_t noticeEnd    = 0;          // 0 = stays until cleared
uint16_t noticeColor  = 0;
char     noticeText[24];

// BLE link state (written by the BLE task, read by loop)
volatile bool     bleConnected = false;
volatile bool     bleSecure    = false;   // encrypted + authenticated + bonded
volatile uint16_t bleConnHandle = 0xFFFF;
volatile uint32_t bleConnId    = 0;       // increments on every new connection
volatile uint32_t bleConnectedAt = 0;
volatile uint16_t bleMtu       = 23;
volatile bool     evPasskey = false, evKick = false, evPaired = false, evLink = false;
volatile bool     pairedThisConn = false;

// ================= SOFTWARE DISPLAY INACTIVITY SLEEP =================
// This blanks/sleeps the ILI9341 controller. It does NOT switch off the
// physical LED backlight; the TFT LED pin remains connected to 3V3.
#define DISPLAY_IDLE_TIMEOUT_MS 60000UL

uint32_t lastActivityTime = 0;
bool displaySleeping = false;

void displayWake() {
  if (!displaySleeping) {
    lastActivityTime = millis();
    return;
  }

  // ILI9341: exit sleep, wait for the controller, then enable display output.
  tft.sendCommand(0x11); // SLPOUT
  delay(120);
  tft.sendCommand(0x29); // DISPON

  displaySleeping = false;
  lastActivityTime = millis();

  // Refresh all regions in case data changed while the display was asleep.
  needTop = true;
  needDot = true;
  needMid = true;
  needBottom = true;
  needCountdown = pairingMode;
  Serial.println("Display awake");
}

void noteActivity() {
  lastActivityTime = millis();
  if (displaySleeping) displayWake();
}

void updateDisplaySleep() {
  if (!displaySleeping &&
      (uint32_t)(millis() - lastActivityTime) >= DISPLAY_IDLE_TIMEOUT_MS) {
    tft.sendCommand(0x28); // DISPOFF
    delay(20);
    tft.sendCommand(0x10); // SLPIN
    displaySleeping = true;
    Serial.println("Display sleep: 60 seconds of inactivity");
  }
}


// ============================ SMALL UTILITIES ================================
static void trim(char* s) {
  char* p = s;
  while (*p == ' ' || *p == '\t') p++;
  if (p != s) memmove(s, p, strlen(p) + 1);
  size_t n = strlen(s);
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = '\0';
}

static void toUpper(char* s) { for (; *s; s++) *s = toupper((unsigned char)*s); }
static void toLower(char* s) { for (; *s; s++) *s = tolower((unsigned char)*s); }

// Printable ASCII only, length within limits
static bool isPlainText(const char* s, size_t maxLen, bool allowEmpty) {
  size_t n = strlen(s);
  if (n > maxLen || (!allowEmpty && n == 0)) return false;
  for (; *s; s++) if (*s < 0x20 || *s > 0x7E) return false;
  return true;
}

// UPI ID format: name@bank  (letters, digits, . _ - before @, letters/digits after)
static bool isValidUpi(const char* s) {
  size_t n = strlen(s);
  if (n < 5 || n > 50) return false;
  const char* at = strchr(s, '@');
  if (!at || strchr(at + 1, '@') || at - s < 2 || strlen(at + 1) < 2) return false;
  for (const char* p = s; p < at; p++)
    if (!isalnum((unsigned char)*p) && *p != '.' && *p != '_' && *p != '-') return false;
  for (const char* p = at + 1; *p; p++)
    if (!isalnum((unsigned char)*p)) return false;
  return true;
}

// "150", "150.5", "150.50" -> paise. Returns false on bad input.
static bool parseAmount(const char* s, uint32_t& paise) {
  uint32_t rupees = 0, frac = 0;
  int digits = 0, fracDigits = 0;
  bool dot = false;
  for (; *s; s++) {
    if (*s == '.' && !dot) { dot = true; continue; }
    if (!isdigit((unsigned char)*s)) return false;
    if (dot) {
      if (++fracDigits > 2) return false;
      frac = frac * 10 + (*s - '0');
    } else {
      if (++digits > 6) return false;          // max 999999 before the check below
      rupees = rupees * 10 + (*s - '0');
    }
  }
  if (digits == 0 && fracDigits == 0) return false;
  if (fracDigits == 1) frac *= 10;
  paise = rupees * 100 + frac;
  return paise <= MAX_AMOUNT_PAISE;
}

// 10000000 paise -> "1,00,000.00" (Indian digit grouping)
static void formatRupees(uint32_t paise, char* out, size_t cap) {
  char d[12];
  snprintf(d, sizeof d, "%lu", (unsigned long)(paise / 100));
  int len = strlen(d);
  char g[20];
  int gi = 0;
  for (int i = 0; i < len; i++) {
    g[gi++] = d[i];
    int left = len - i - 1;                    // digits remaining after this one
    if (left > 0 && (left == 3 || (left > 3 && (left - 3) % 2 == 0))) g[gi++] = ',';
  }
  g[gi] = '\0';
  snprintf(out, cap, "%s.%02lu", g, (unsigned long)(paise % 100));
}

// Append to a fixed buffer (safe, never overflows)
static void sbAdd(char* buf, size_t cap, size_t& pos, const char* s) {
  while (*s && pos + 1 < cap) buf[pos++] = *s++;
  buf[pos] = '\0';
}

// Append with URL percent-encoding (spaces and symbols in names/notes)
static void sbAddEncoded(char* buf, size_t cap, size_t& pos, const char* s) {
  static const char hex[] = "0123456789ABCDEF";
  for (; *s; s++) {
    unsigned char c = *s;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      if (pos + 1 >= cap) break;
      buf[pos++] = c;
    } else {
      if (pos + 3 >= cap) break;
      buf[pos++] = '%';
      buf[pos++] = hex[c >> 4];
      buf[pos++] = hex[c & 0x0F];
    }
  }
  buf[pos] = '\0';
}

// =============================== SETTINGS (NVS) ==============================
void loadSettings() {
  strlcpy(cfg.upi, DEF_UPI, sizeof cfg.upi);
  strlcpy(cfg.name, DEF_NAME, sizeof cfg.name);
  strlcpy(cfg.top1, DEF_TOP1, sizeof cfg.top1);
  strlcpy(cfg.top2, DEF_TOP2, sizeof cfg.top2);
  strlcpy(cfg.bottom, DEF_BOTTOM, sizeof cfg.bottom);
  cfg.clearMin = DEF_CLEARMIN;
  cfg.pinSet = false;

  if (!prefs.begin("upiqr", true)) return;     // first boot: nothing saved yet
  if (prefs.isKey("upi"))  prefs.getString("upi", cfg.upi, sizeof cfg.upi);
  if (prefs.isKey("name")) prefs.getString("name", cfg.name, sizeof cfg.name);
  if (prefs.isKey("top1")) prefs.getString("top1", cfg.top1, sizeof cfg.top1);
  if (prefs.isKey("top2")) prefs.getString("top2", cfg.top2, sizeof cfg.top2);
  if (prefs.isKey("bot"))  prefs.getString("bot", cfg.bottom, sizeof cfg.bottom);
  cfg.clearMin = prefs.getUChar("clr", DEF_CLEARMIN);
  cfg.pinSet = prefs.getBool("pinset", false);
  if (cfg.pinSet) {
    prefs.getBytes("salt", cfg.pinSalt, sizeof cfg.pinSalt);
    prefs.getBytes("hash", cfg.pinHash, sizeof cfg.pinHash);
  }
  prefs.end();
}

void saveString(const char* key, const char* value) {
  prefs.begin("upiqr", false);
  prefs.putString(key, value);
  prefs.end();
}

void saveClearMin() {
  prefs.begin("upiqr", false);
  prefs.putUChar("clr", cfg.clearMin);
  prefs.end();
}

// ================================ ADMIN PIN ==================================
static void hashPin(const char* pin, const uint8_t salt[16], uint8_t out[32]) {
  uint8_t buf[16 + 8];
  size_t n = strlen(pin);
  memcpy(buf, salt, 16);
  memcpy(buf + 16, pin, n);
  mbedtls_sha256(buf, 16 + n, out, 0);
  for (int i = 1; i < PIN_HASH_ROUNDS; i++) mbedtls_sha256(out, 32, out, 0);
}

static bool isValidPin(const char* pin) {
  size_t n = strlen(pin);
  if (n < 4 || n > 8) return false;
  for (; *pin; pin++) if (!isdigit((unsigned char)*pin)) return false;
  return true;
}

void storePin(const char* pin) {
  esp_fill_random(cfg.pinSalt, sizeof cfg.pinSalt);
  hashPin(pin, cfg.pinSalt, cfg.pinHash);
  cfg.pinSet = true;
  prefs.begin("upiqr", false);
  prefs.putBytes("salt", cfg.pinSalt, sizeof cfg.pinSalt);
  prefs.putBytes("hash", cfg.pinHash, sizeof cfg.pinHash);
  prefs.putBool("pinset", true);
  prefs.end();
}

bool checkPin(const char* pin) {
  if (!cfg.pinSet || !isValidPin(pin)) return false;
  uint8_t h[32];
  hashPin(pin, cfg.pinSalt, h);
  uint8_t diff = 0;                            // constant-time compare
  for (int i = 0; i < 32; i++) diff |= h[i] ^ cfg.pinHash[i];
  return diff == 0;
}

bool isAdmin(uint8_t src) {
  Session& s = sessions[src];
  if (!s.admin) return false;
  if (src == SRC_BLE && (s.connId != bleConnId || !bleSecure)) return false;
  if (millis() - s.lastActive > ADMIN_IDLE_MS) { s.admin = false; return false; }
  s.lastActive = millis();
  return true;
}

void loginSession(uint8_t src) {
  sessions[src].admin = true;
  sessions[src].connId = bleConnId;
  sessions[src].lastActive = millis();
}

// ============================ UPI STRING BUILDER ==============================
// upi://pay?pa=<upi>&pn=<name>&am=<amount>&cu=INR&tn=<note>
void buildUpiUri(char* buf, size_t cap) {
  size_t pos = 0;
  buf[0] = '\0';
  sbAdd(buf, cap, pos, "upi://pay?pa=");
  sbAdd(buf, cap, pos, cfg.upi);
  sbAdd(buf, cap, pos, "&pn=");
  sbAddEncoded(buf, cap, pos, cfg.name[0] ? cfg.name : cfg.upi);
  if (amountPaise) {
    char am[16];
    snprintf(am, sizeof am, "&am=%lu.%02lu",
             (unsigned long)(amountPaise / 100), (unsigned long)(amountPaise % 100));
    sbAdd(buf, cap, pos, am);
  }
  sbAdd(buf, cap, pos, "&cu=INR");
  if (note[0]) {
    sbAdd(buf, cap, pos, "&tn=");
    sbAddEncoded(buf, cap, pos, note);
  }
}

// ================================ DRAWING ====================================
// Largest text size (1..maxSize) that fits in maxWidth pixels
static uint8_t fitSize(size_t chars, uint8_t maxSize, int16_t maxWidth) {
  for (uint8_t s = maxSize; s > 1; s--)
    if ((int16_t)(chars * 6 * s) <= maxWidth) return s;
  return 1;
}

static void drawCentered(const char* s, int16_t y, uint8_t size, uint16_t fg, uint16_t bg) {
  int16_t w = strlen(s) * 6 * size;
  tft.setTextSize(size);
  tft.setTextColor(fg, bg);
  tft.setCursor(max(0, (SCR_W - w) / 2), y);
  tft.print(s);
}

// Rupee sign (5x7 bitmap, drawn in a 6x8 character cell)
static void drawRupee(int16_t x, int16_t y, uint8_t size, uint16_t color) {
  static const uint8_t glyph[7] = {0x1F, 0x02, 0x1F, 0x02, 0x1C, 0x06, 0x03};
  for (int r = 0; r < 7; r++)
    for (int c = 0; c < 5; c++)
      if (glyph[r] & (0x10 >> c)) tft.fillRect(x + c * size, y + r * size, size, size, color);
}

// Small dot in the top-right corner: green = owner phone connected securely
void drawLinkDot() {
  uint16_t color = C_TOP_BG;
  if (bleConnected) color = bleSecure ? C_OK : C_WARN;
  tft.fillCircle(SCR_W - 9, 9, 4, color);
}

void drawTop() {
  tft.fillRect(0, 0, SCR_W, TOP_H, C_TOP_BG);
  const int16_t maxW = SCR_W - 24;             // leave room for the link dot
  if (cfg.top2[0]) {
    drawCentered(cfg.top1, 8, fitSize(strlen(cfg.top1), 2, maxW), C_TOP_FG, C_TOP_BG);
    drawCentered(cfg.top2, 30, fitSize(strlen(cfg.top2), 2, maxW), C_TOP_FG, C_TOP_BG);
  } else {
    uint8_t s = fitSize(strlen(cfg.top1), 3, maxW);   // top title font change 1 for small 2 for little bigger size
    drawCentered(cfg.top1, (TOP_H - 8 * s) / 2, s, C_TOP_FG, C_TOP_BG);
  }
  drawLinkDot();
}

// Called by esp_qrcode_generate() once the QR is encoded
static void qrDrawCallback(esp_qrcode_handle_t qr) {
  const int n = esp_qrcode_get_size(qr);
  const int avail = min(SCR_W, MID_H) - 4;
  int scale = avail / (n + 2 * QR_QUIET);
  if (scale < 1) scale = 1;
  const int px = n * scale;
  const int x0 = (SCR_W - px) / 2;
  const int y0 = MID_Y + (MID_H - px) / 2;

  // Draw each row as runs of black modules -> far fewer SPI transfers
  tft.startWrite();
  for (int y = 0; y < n; y++) {
    int x = 0;
    while (x < n) {
      if (!esp_qrcode_get_module(qr, x, y)) { x++; continue; }
      int start = x;
      while (x < n && esp_qrcode_get_module(qr, x, y)) x++;
      tft.writeFillRect(x0 + start * scale, y0 + y * scale, (x - start) * scale, scale, C_QR);
    }
  }
  tft.endWrite();
}

void drawQr() {
  static char uri[256];
  buildUpiUri(uri, sizeof uri);
  Serial.printf("QR: %s\n", uri);

  esp_qrcode_config_t qc;
  qc.display_func = qrDrawCallback;
  qc.max_qrcode_version = 10;
  qc.qrcode_ecc_level = ESP_QRCODE_ECC_MED;    // 15% damage tolerance
  if (esp_qrcode_generate(&qc, uri) != ESP_OK)
    drawCentered("QR ERROR", MID_Y + MID_H / 2 - 8, 2, C_ERR, C_MID_BG);
}

void drawSetupScreen() {
  drawCentered("SETUP REQUIRED", MID_Y + 20, 2, C_ERR, C_MID_BG);
  drawCentered("1. Hold BOOT button 3 sec", MID_Y + 70, 1, C_TEXT, C_MID_BG);
  drawCentered("2. Open web page > Connect", MID_Y + 90, 1, C_TEXT, C_MID_BG);
  drawCentered("3. Enter code shown here", MID_Y + 110, 1, C_TEXT, C_MID_BG);
  drawCentered("4. Set PIN and UPI ID", MID_Y + 130, 1, C_TEXT, C_MID_BG);
  drawCentered(deviceName, MID_Y + 180, 2, C_TOP_BG, C_MID_BG);
}

void drawPairCountdown() {
  int32_t left = (int32_t)(pairingUntil - millis()) / 1000;
  char b[24];
  snprintf(b, sizeof b, "Time left: %2ld s ", (long)max<int32_t>(left, 0));
  drawCentered(b, MID_Y + 196, 1, C_TEXT, C_MID_BG);
}

void drawPairingScreen() {
  drawCentered("PAIRING MODE", MID_Y + 12, 2, C_TOP_BG, C_MID_BG);
  drawCentered(deviceName, MID_Y + 42, 2, C_TEXT, C_MID_BG);
  drawCentered("Open web page > Connect", MID_Y + 72, 1, C_TEXT, C_MID_BG);
  drawCentered("then enter this code:", MID_Y + 86, 1, C_TEXT, C_MID_BG);
  char code[8];
  if (pairPasskey) snprintf(code, sizeof code, "%06lu", (unsigned long)pairPasskey);
  else strcpy(code, "------");
  drawCentered(code, MID_Y + 120, 4, pairPasskey ? C_ERR : C_TEXT, C_MID_BG);
  drawPairCountdown();
}

void drawMid() {
  tft.fillRect(0, MID_Y, SCR_W, MID_H, C_MID_BG);
  if (pairingMode)      drawPairingScreen();
  else if (!cfg.upi[0]) drawSetupScreen();
  else                  drawQr();
}

// Draw the two small touch controls in the bottom bar.
static void drawTouchButton(int16_t x, const char* label) {
  const int16_t y = BOT_Y + 6;
  const int16_t w = 70;
  const int16_t h = 36;

  tft.fillRoundRect(x, y, w, h, 6, C_TOP_BG);
  tft.drawRoundRect(x, y, w, h, 6, C_TOP_FG);
  tft.setTextSize(1);
  tft.setTextColor(C_TOP_FG, C_TOP_BG);
  int16_t textW = strlen(label) * 6;
  tft.setCursor(x + (w - textW) / 2, y + 14);
  tft.print(label);
}


void drawBottom() {
  tft.fillRect(0, BOT_Y, SCR_W, BOT_H, C_BOT_BG);

  // Use the full width of the bottom section
  const int16_t contentLeft = 4;
  const int16_t contentWidth = SCR_W - 8;

  if (noticeActive) {
    uint8_t textSize = fitSize(strlen(noticeText), 2, contentWidth);
    int16_t textW = strlen(noticeText) * 6 * textSize;
    int16_t x = contentLeft + (contentWidth - textW) / 2;
    int16_t y = BOT_Y + (BOT_H - 8 * textSize) / 2;

    tft.setTextSize(textSize);
    tft.setTextColor(noticeColor, C_BOT_BG);
    tft.setCursor(x, y);
    tft.print(noticeText);

  } else if (amountPaise) {
    char amt[20];
    formatRupees(amountPaise, amt, sizeof amt);

    uint8_t textSize = fitSize(strlen(amt) + 2, 2, contentWidth - 8); //Bottom Number Font Size
    int16_t w = (strlen(amt) + 2) * 6 * textSize;
    int16_t x = contentLeft + (contentWidth - w) / 2;
    int16_t y = BOT_Y + (BOT_H - 8 * textSize) / 2;

    drawRupee(x, y, textSize, C_AMOUNT);
    tft.setTextSize(textSize);
    tft.setTextColor(C_AMOUNT, C_BOT_BG);
    tft.setCursor(x + 12 * textSize, y);
    tft.print(amt);

  } else {
    const char* txt = cfg.bottom[0] ? cfg.bottom : "SCAN & PAY";

    uint8_t textSize = fitSize(strlen(txt), 2, contentWidth - 8);
    int16_t textW = strlen(txt) * 6 * textSize;
    int16_t x = contentLeft + (contentWidth - textW) / 2;
    int16_t y = BOT_Y + (BOT_H - 8 * textSize) / 2;

    tft.setTextSize(textSize);
    tft.setTextColor(C_BOT_FG, C_BOT_BG);
    tft.setCursor(x, y);
    tft.print(txt);
  }
}


void showNotice(const char* text, uint16_t color, uint32_t ms) {
  strlcpy(noticeText, text, sizeof noticeText);
  noticeColor = color;
  noticeActive = true;
  noticeEnd = ms ? millis() + ms : 0;
  needBottom = true;
}

void clearNotice() {
  if (!noticeActive) return;
  noticeActive = false;
  needBottom = true;
}

// Draw only the parts that changed
void render() {
  if (displaySleeping) return;
  if (needTop)    { drawTop();    needTop = false; needDot = false; }
  if (needDot)    { drawLinkDot(); needDot = false; }
  if (needMid)    { drawMid();    needMid = false; needCountdown = false; }
  if (needBottom) { drawBottom(); needBottom = false; }
  if (needCountdown && pairingMode) { drawPairCountdown(); needCountdown = false; }
}

// ================================ AMOUNT ======================================
void setAmount(uint32_t paise) {
  amountPaise = paise;
  amountSetAt = millis();
  if (!paise) note[0] = '\0';                  // note belongs to one bill
  needMid = needBottom = true;
}

// ================================ PAIRING =====================================
void startPairing() {
#if ENABLE_BLE
  pairPasskey = 0;
  pairingUntil = millis() + PAIR_WINDOW_MS;
  pairingMode = true;
  // Free the single connection slot so the owner's phone can connect
  if (bleConnected && !bleSecure) NimBLEDevice::getServer()->disconnect(bleConnHandle);
  if (!bleConnected) NimBLEDevice::startAdvertising();
  needMid = true;
  Serial.println("Pairing mode ON (60 s)");
#else
  showNotice("BLE DISABLED", C_WARN, 3000);
#endif
}

void endPairing() {
  if (!pairingMode) return;
  pairingMode = false;
  pairPasskey = 0;
  needMid = true;
  Serial.println("Pairing mode OFF");
}

void factoryReset() {
  tft.fillScreen(C_ERR);
  drawCentered("FACTORY RESET", SCR_H / 2 - 8, 2, C_TOP_FG, C_ERR);
  prefs.begin("upiqr", false);
  prefs.clear();
  prefs.end();
#if ENABLE_BLE
  NimBLEDevice::deleteAllBonds();
#endif
  Serial.println("Factory reset done, restarting...");
  delay(1500);
  ESP.restart();
}

// ============================== REPLIES ======================================
#if ENABLE_BLE
NimBLECharacteristic* chrStatus = nullptr;

// Send one line to the phone. Lines end with '\n' and are split into
// MTU-sized chunks, so the web page can rebuild long lines.
void bleSendLine(const char* line) {
  if (!bleConnected || !bleSecure || !chrStatus) return;
  char buf[CMD_MAX_LEN + 40];
  size_t len = strlcpy(buf, line, sizeof buf - 1);
  if (len > sizeof buf - 2) len = sizeof buf - 2;
  buf[len++] = '\n';
  size_t chunk = bleMtu > 3 ? bleMtu - 3 : 20;
  for (size_t off = 0; off < len; off += chunk) {
    size_t n = min(chunk, len - off);
    chrStatus->notify((const uint8_t*)buf + off, n);
    delay(4);                                  // give the BLE stack time to send
  }
}
#endif

void reply(uint8_t src, const char* fmt, ...) {
  char line[CMD_MAX_LEN + 32];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
#if ENABLE_BLE
  if (src == SRC_BLE) { bleSendLine(line); Serial.printf("[BLE] %s\n", line); return; }
#endif
  Serial.println(line);
}

// ============================ COMMAND HANDLER ================================
// Returns true if the source may run owner-only commands
static bool requireAdmin(uint8_t src) {
  if (!cfg.pinSet) { reply(src, "ERR SET PIN FIRST (SETPIN=xxxx)"); return false; }
  if (!isAdmin(src)) { reply(src, "ERR LOGIN REQUIRED"); return false; }
  return true;
}

void sendAllSettings(uint8_t src) {
  char amt[20] = "0";
  if (amountPaise) snprintf(amt, sizeof amt, "%lu.%02lu",
                            (unsigned long)(amountPaise / 100), (unsigned long)(amountPaise % 100));
  reply(src, "DEV=%s", deviceName);
  reply(src, "FW=%s", FW_VERSION);
  reply(src, "UPI=%s", cfg.upi);
  reply(src, "NAME=%s", cfg.name);
  reply(src, "TOP1=%s", cfg.top1);
  reply(src, "TOP2=%s", cfg.top2);
  reply(src, "BOT=%s", cfg.bottom);
  reply(src, "AMT=%s", amt);
  reply(src, "NOTE=%s", note);
  reply(src, "TIMEOUT=%u", cfg.clearMin);
  reply(src, "PIN=%s", cfg.pinSet ? "SET" : "NOTSET");
  reply(src, "ADMIN=%d", isAdmin(src) ? 1 : 0);
  reply(src, "OK GET");
}

void sendHelp(uint8_t src) {
  reply(src, "AMT=150.00 | CLR | NOTE=text | GET");
  reply(src, "SETPIN=1234 | LOGIN=1234 | LOGOUT");
  reply(src, "UPI=id@bank | NAME= | TOP1= | TOP2= | BOT=");
  reply(src, "TIMEOUT=min | UNPAIR");
  reply(src, "OK HELP");
}

// Owner-only text field update (NAME, TOP1, TOP2, BOT)
static void setTextField(uint8_t src, const char* key, const char* nvsKey,
                         char* field, size_t cap, const char* val, bool allowEmpty) {
  if (!requireAdmin(src)) return;
  if (!isPlainText(val, cap - 1, allowEmpty)) { reply(src, "ERR %s: max %u chars", key, (unsigned)(cap - 1)); return; }
  strlcpy(field, val, cap);
  saveString(nvsKey, field);
  needTop = needMid = needBottom = true;
  reply(src, "OK %s=%s", key, field);
}

void handleCommand(uint8_t src, char* line) {
  trim(line);
  if (!line[0]) return;

  // Split "KEY=VALUE"
  char* val = strchr(line, '=');
  if (val) *val++ = '\0';
  else     val = line + strlen(line);
  trim(line);
  trim(val);
  toUpper(line);
  const char* key = line;

  // ---------- cashier commands ----------
  if (!strcmp(key, "HELP")) { sendHelp(src); return; }
  if (!strcmp(key, "GET"))  { sendAllSettings(src); return; }
  if (!strcmp(key, "PING")) { reply(src, "OK PONG"); return; }

  if (!strcmp(key, "AMT")) {
    uint32_t p;
    if (!parseAmount(val, p)) { reply(src, "ERR AMT: use 0 to 100000.00"); return; }
    setAmount(p);
    reply(src, "OK AMT=%lu.%02lu", (unsigned long)(p / 100), (unsigned long)(p % 100));
    return;
  }
  if (!strcmp(key, "CLR")) { setAmount(0); reply(src, "OK AMT=0"); return; }

  if (!strcmp(key, "NOTE")) {
    if (!isPlainText(val, sizeof note - 1, true)) { reply(src, "ERR NOTE: max %u chars", (unsigned)(sizeof note - 1)); return; }
    strlcpy(note, val, sizeof note);
    needMid = true;
    reply(src, "OK NOTE=%s", note);
    return;
  }

  // ---------- login ----------
  if (!strcmp(key, "LOGIN")) {
    if (!cfg.pinSet) { reply(src, "ERR SET PIN FIRST (SETPIN=xxxx)"); return; }
    if (pinLockUntil && (int32_t)(pinLockUntil - millis()) > 0) {
      reply(src, "ERR LOCKED %lus", (unsigned long)((pinLockUntil - millis()) / 1000));
      return;
    }
    if (checkPin(val)) {
      pinFails = 0;
      pinLockUntil = 0;
      loginSession(src);
      reply(src, "OK LOGIN");
    } else {
      sessions[src].admin = false;
      if (++pinFails >= PIN_MAX_TRIES) {
        pinFails = 0;
        pinLockUntil = millis() + PIN_LOCK_MS;
        reply(src, "ERR WRONG PIN - LOCKED %lus", (unsigned long)(PIN_LOCK_MS / 1000));
      } else {
        reply(src, "ERR WRONG PIN (%u tries left)", PIN_MAX_TRIES - pinFails);
      }
    }
    return;
  }
  if (!strcmp(key, "LOGOUT")) { sessions[src].admin = false; reply(src, "OK LOGOUT"); return; }

  if (!strcmp(key, "SETPIN")) {
    if (cfg.pinSet && !isAdmin(src)) { reply(src, "ERR LOGIN REQUIRED"); return; }
    if (!isValidPin(val)) { reply(src, "ERR PIN: 4 to 8 digits"); return; }
    storePin(val);
    loginSession(src);
    reply(src, "OK PIN SET");
    return;
  }

  // ---------- owner commands ----------
  if (!strcmp(key, "UPI")) {
    if (!requireAdmin(src)) return;
    char v[51];
    strlcpy(v, val, sizeof v);
    toLower(v);
    if (!isValidUpi(v)) { reply(src, "ERR UPI: format name@bank"); return; }
    strlcpy(cfg.upi, v, sizeof cfg.upi);
    saveString("upi", cfg.upi);
    needMid = true;
    showNotice("UPI ID UPDATED", C_OK, 4000);   // visible to staff and owner
    reply(src, "OK UPI=%s", cfg.upi);
    return;
  }
  if (!strcmp(key, "NAME")) { setTextField(src, "NAME", "name", cfg.name, sizeof cfg.name, val, false); return; }
  if (!strcmp(key, "TOP1")) { setTextField(src, "TOP1", "top1", cfg.top1, sizeof cfg.top1, val, true); return; }
  if (!strcmp(key, "TOP2")) { setTextField(src, "TOP2", "top2", cfg.top2, sizeof cfg.top2, val, true); return; }
  if (!strcmp(key, "BOT"))  { setTextField(src, "BOT", "bot", cfg.bottom, sizeof cfg.bottom, val, true); return; }

  if (!strcmp(key, "TIMEOUT")) {
    if (!requireAdmin(src)) return;
    int m = atoi(val);
    if (!isdigit((unsigned char)val[0]) || m < 0 || m > 60) { reply(src, "ERR TIMEOUT: 0 to 60 min"); return; }
    cfg.clearMin = m;
    saveClearMin();
    reply(src, "OK TIMEOUT=%d", m);
    return;
  }

#if ENABLE_BLE
  if (!strcmp(key, "UNPAIR")) {
    if (!requireAdmin(src)) return;
    reply(src, "OK UNPAIR - all phones removed");
    NimBLEDevice::deleteAllBonds();
    if (bleConnected) evKick = true;
    return;
  }
#endif

  reply(src, "ERR UNKNOWN %s (send HELP)", key);
}

// A message may hold several lines
void processText(uint8_t src, char* text) {
#if ENABLE_BLE
  if (src == SRC_BLE && !bleSecure) return;    // never trust an unpaired link
#endif
  noteActivity();
  char* save = nullptr;
  for (char* line = strtok_r(text, "\n", &save); line; line = strtok_r(nullptr, "\n", &save))
    handleCommand(src, line);
}

// ================================= BLE =======================================
#if ENABLE_BLE
class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer*, NimBLEConnInfo& ci) override {
    bleConnHandle = ci.getConnHandle();
    bleConnId = bleConnId + 1;
    bleConnectedAt = millis();
    bleSecure = false;
    bleMtu = 23;
    pairedThisConn = false;
    bleConnected = true;
    evLink = true;
    // Ask the phone to encrypt now: a paired phone re-encrypts silently,
    // a new phone must enter the code shown on the screen.
    NimBLEDevice::startSecurity(ci.getConnHandle());
  }

  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int) override {
    bleConnected = false;
    bleSecure = false;
    bleConnHandle = 0xFFFF;
    evLink = true;                             // advertising restarts automatically
  }

  void onMTUChange(uint16_t mtu, NimBLEConnInfo&) override { bleMtu = mtu; }

  // A new phone wants to pair: make a random 6-digit code
  uint32_t onPassKeyDisplay() override {
    uint32_t key = esp_random() % 1000000;
    pairedThisConn = true;
    if (pairingMode) { pairPasskey = key; evPasskey = true; }
    else             { evKick = true; }        // code is never shown -> pairing fails
    return key;
  }

  void onAuthenticationComplete(NimBLEConnInfo& ci) override {
    if (!ci.isEncrypted() || !ci.isAuthenticated() || !ci.isBonded()) { evKick = true; return; }
    if (pairedThisConn && !pairingMode) { evKick = true; return; }
    bleSecure = true;
    if (pairedThisConn) evPaired = true;
    evLink = true;
  }
};

class CmdCallbacks : public NimBLECharacteristicCallbacks {
  // Runs in the BLE task: only copy the text, loop() does the work
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
    CmdMsg m;
    m.src = SRC_BLE;
    NimBLEAttValue v = c->getValue();
    size_t n = min((size_t)v.length(), (size_t)CMD_MAX_LEN);
    memcpy(m.text, v.data(), n);
    m.text[n] = '\0';
    xQueueSend(cmdQueue, &m, 0);
  }
};

void bleBegin() {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_BT);
  snprintf(deviceName, sizeof deviceName, "%s%02X%02X", BLE_NAME_PREFIX, mac[4], mac[5]);

  NimBLEDevice::init(deviceName);
  NimBLEDevice::setMTU(185);
  NimBLEDevice::setSecurityAuth(true, true, true);         // bonding, MITM, Secure Connections
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);  // we show the code, phone types it

  NimBLEServer* server = NimBLEDevice::createServer();
  server->setCallbacks(new ServerCallbacks());
  server->advertiseOnDisconnect(true);

  NimBLEService* svc = server->createService(SVC_UUID);
  NimBLECharacteristic* cmd = svc->createCharacteristic(
      CMD_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN);
  cmd->setCallbacks(new CmdCallbacks());
  chrStatus = svc->createCharacteristic(
      STATUS_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC |
                   NIMBLE_PROPERTY::READ_AUTHEN | NIMBLE_PROPERTY::NOTIFY);

  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->enableScanResponse(true);               // name goes in the scan response
  adv->setName(deviceName);
  adv->addServiceUUID(SVC_UUID);               // web page filters on this UUID
  adv->start();

  Serial.printf("BLE ready: %s (%d paired phones)\n", deviceName, NimBLEDevice::getNumBonds());
}

// Handle events raised by the BLE task (runs in loop)
void bleService() {
  if (evKick) {
    evKick = false;
    if (bleConnected) NimBLEDevice::getServer()->disconnect(bleConnHandle);
    Serial.println("BLE: unauthorised phone disconnected");
  }
  if (evPasskey) {
    evPasskey = false;
    needMid = true;                            // show the pairing code
  }
  if (evPaired) {
    evPaired = false;
    endPairing();
    showNotice("PHONE PAIRED", C_OK, 3000);
    Serial.println("BLE: new phone paired");
  }
  if (evLink) {
    evLink = false;
    needDot = true;
    if (!bleConnected) sessions[SRC_BLE].admin = false;
    Serial.printf("BLE: %s\n", bleConnected ? (bleSecure ? "secure link" : "connected") : "disconnected");
  }
  // Drop any link that does not become secure in time
  uint32_t guard = pairingMode ? PAIR_WINDOW_MS : SECURE_GUARD_MS;
  if (bleConnected && !bleSecure && millis() - bleConnectedAt > guard) {
    bleConnectedAt = millis();
    NimBLEDevice::getServer()->disconnect(bleConnHandle);
  }
}
#endif

// ============================= INPUT SERVICES ================================
// BOOT button: hold 3 s = pairing, hold 10 s = factory reset
void serviceButton() {
  static bool     down = false;
  static uint32_t t0 = 0;
  static uint8_t  stage = 0;
  const bool pressed = digitalRead(BTN_PIN) == LOW;
  const uint32_t now = millis();
  if (pressed) noteActivity();

  if (pressed && !down) {
    down = true; t0 = now; stage = 0;
  } else if (pressed && down) {
    uint32_t held = now - t0;
    if (stage < 1 && held >= HOLD_PAIR_MS)  { stage = 1; showNotice("RELEASE: PAIR", C_WARN, 0); }
    if (stage < 2 && held >= HOLD_RESET_MS) { stage = 2; showNotice("RELEASE: RESET", C_ERR, 0); }
  } else if (!pressed && down) {
    down = false;
    if (now - t0 < 50) return;                 // ignore contact bounce
    clearNotice();
    if (stage == 2)       factoryReset();
    else if (stage == 1)  startPairing();
    else if (pairingMode) endPairing();
  }
}

#if ENABLE_SERIAL_CMDS
// Non-blocking line reader for the Serial Monitor
void serviceSerial() {
  static char   buf[CMD_MAX_LEN + 1];
  static size_t n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (n) { buf[n] = '\0'; processText(SRC_SERIAL, buf); n = 0; }
    } else if (n < CMD_MAX_LEN) {
      buf[n++] = c;
    }
  }
}
#endif

// Timers: amount auto-clear, pairing timeout, notice expiry, countdown
void serviceTimers() {
  const uint32_t now = millis();

  if (amountPaise && cfg.clearMin && now - amountSetAt > cfg.clearMin * 60000UL) {
    setAmount(0);
    Serial.println("Amount auto-cleared");
#if ENABLE_BLE
    bleSendLine("AMT=0");
#endif
  }

  if (pairingMode) {
    if ((int32_t)(pairingUntil - now) <= 0) endPairing();
    static uint32_t lastTick = 0;
    if (now - lastTick >= 1000) { lastTick = now; needCountdown = true; }
  }

  if (noticeActive && noticeEnd && (int32_t)(noticeEnd - now) <= 0) clearNotice();
}
// for touch screen problem solution

void serviceTouch() {
  static bool wasTouched = false;

  if (ts.touched()) {
    TS_Point p = ts.getPoint();

    // Wake the display and reset inactivity timer
    noteActivity();

    if (!wasTouched) {
      Serial.printf(
        "Touch detected: Raw X=%d, Raw Y=%d, Pressure=%d\n",
        p.x, p.y, p.z
      );
    }

    wasTouched = true;
  } else {
    wasTouched = false;
  }
}

// for landscape orientation
// void serviceTouch() {
//   static bool wasTouched = false;

//   if (ts.touched()) {
//     noteActivity();
//     TS_Point p = ts.getPoint();

//     Serial.printf("Raw Touch X: %d  Y: %d  Pressure: %d\n",
//               p.x, p.y, p.z);

//     // int x = map(p.x, 3605, 606, 0, 319);
//     // int y = map(p.y, 3605, 605, 0, 239);
//     x = constrain(x, 0, 319);
//     y = constrain(y, 0, 239);

//     if (!wasTouched) {
//       Serial.printf("Touch X: %d  Y: %d  Pressure: %d\n", x, y, p.z);

//       if (cfg.upi[0] && !pairingMode &&
//           y >= BOT_Y + 4 && y <= SCR_H - 2) {
//         if (x >= 4 && x <= 74) {
//           setAmount(0);
//           showNotice("QR CLEARED", C_OK, 1200);
// #if ENABLE_BLE
//           bleSendLine("AMT=0");
//           bleSendLine("NOTE=");
// #endif
//           Serial.println("Touch action: CLEAR");
//         } else if (x >= 246 && x <= 316) {
//           clearNotice();
//           needTop = true;
//           needMid = true;
//           needBottom = true;
//           Serial.println("Touch action: HOME");
//         }
//       }
//     }
//     wasTouched = true;
//   } else {
//     wasTouched = false;
//   }
// }

// ================================ SETUP / LOOP ===============================
void setup() {
  Serial.begin(115200);
  pinMode(BTN_PIN, INPUT_PULLUP);
  lastActivityTime = millis();

  SPI.begin(18, 19, 23, TFT_CS);

tft.begin(TFT_SPI_HZ);
tft.setRotation(0);  // Portrate

ts.begin();
ts.setRotation(0);  // Touch portrate

tft.fillScreen(C_MID_BG);

  loadSettings();
  cmdQueue = xQueueCreate(6, sizeof(CmdMsg));

#if ENABLE_BLE
  bleBegin();
#endif

  Serial.printf("\nSmart UPI QR Display v%s - send HELP for commands\n", FW_VERSION);
  if (!cfg.pinSet) Serial.println("No admin PIN yet: send SETPIN=xxxx");
}

void loop() {
  serviceButton();
  serviceTouch();
#if ENABLE_SERIAL_CMDS
  serviceSerial();
#endif
#if ENABLE_BLE
  bleService();
#endif

  CmdMsg m;
  while (xQueueReceive(cmdQueue, &m, 0) == pdTRUE) processText(m.src, m.text);

  serviceTimers();
  updateDisplaySleep();
  render();
  delay(5);
}
