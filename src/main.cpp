#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <WiFi.h>
#include <TFT_eSPI.h>
#include <TJpg_Decoder.h>
#include <FastLED.h>
#include <RotaryEncoder.h>
#include <ArduinoJson.h>
#include <Audio.h>
#include <BleKeyboard.h>
#include <vector>

// --- HARDWARE PINOUT (LILYGO T-Embed CC1101) ---
#define PIN_POWER_ON  15
#define TFT_BL_PIN    21
#define SD_CS_PIN     13
#define SPI_MOSI_PIN  9
#define SPI_MISO_PIN  10
#define SPI_SCK_PIN   11

#define ENC_A_PIN     4
#define ENC_B_PIN     5
#define ENC_BTN_PIN   0
#define BACK_BTN_PIN  6

#define LED_DATA_PIN  14
#define NUM_LEDS      8

#define I2S_BCLK_PIN  46
#define I2S_LRC_PIN   45
#define I2S_DOUT_PIN  7

// --- OBJECTS ---
TFT_eSPI tft = TFT_eSPI();
RotaryEncoder encoder(ENC_A_PIN, ENC_B_PIN, RotaryEncoder::LatchMode::TWO03);
CRGB leds[NUM_LEDS];
Audio audio;
BleKeyboard bleKeyboard("TEmbed MediaOS", "LILYGO", 100);

// --- CONFIG & THEMES ---
struct Theme {
    const char* name;
    uint16_t primary;
    uint16_t secondary;
    uint16_t bg;
    uint32_t ledHex;
};

Theme themes[] = {
    {"Bruce Purple", 0x981F, 0xF81F, 0x0000, 0x9900FF},
    {"Hacker Green", 0x07E0, 0x03E0, 0x0000, 0x00FF00},
    {"Cyber Cyan",   0x07FF, 0x041F, 0x0000, 0x00FFFF},
    {"Crimson Red",  0xF800, 0x8000, 0x0000, 0xFF0000},
    {"Amber Gold",   0xFD20, 0xC400, 0x0000, 0xFFAA00}
};
const int NUM_THEMES = 5;

const char* ledModes[] = {"Off", "Solid", "Pulse", "Rainbow", "Audio Reactive"};
const int NUM_LED_MODES = 5;

struct AppConfig {
    int themeIdx = 0;
    int ledMode = 1;
    int brightness = 220;
    int volume = 14; // 0..21
    String wifiSsid = "";
    String wifiPass = "";
} cfg;

// --- STATES ---
enum AppState {
    STATE_MAIN_MENU,
    STATE_VIDEO_LIST,
    STATE_VIDEO_AUDIO_CHOICE,
    STATE_VIDEO_CUSTOM_MP3_LIST,
    STATE_VIDEO_PLAYING,
    STATE_MUSIC_LIST,
    STATE_MUSIC_PLAYING,
    STATE_ONLINE_LIST,
    STATE_ONLINE_PLAYING,
    STATE_BLE_REMOTE,
    STATE_SETTINGS,
    STATE_WIFI_SCAN,
    STATE_WIFI_KEYBOARD
};

AppState currentState = STATE_MAIN_MENU;
int menuIndex = 0;
int listIndex = 0;
int scrollOffset = 0;

std::vector<String> fileList;
std::vector<String> streamNames;
std::vector<String> streamUrls;
std::vector<String> wifiNetworks;

String selectedVideoPath = "";
String selectedAudioPath = "";
String currentTrackTitle = "";
int videoAudioMode = 0; // 0=Original, 1=Custom MP3, 2=Mute

// --- PSRAM VIDEO BUFFER ---
uint8_t* mjpegBuf = nullptr;
const size_t MJPEG_BUF_SIZE = 120 * 1024; // 120KB per frame in PSRAM
File mjpegFile;
unsigned long lastFrameMs = 0;
int targetFps = 20;

// --- AUDIO SYNC ---
volatile bool audioActive = false;
SemaphoreHandle_t spiMutex;

// --- HELPERS ---
void IRAM_ATTR checkPosition() {
    encoder.tick();
}

int readEncoderDelta() {
    static int lastPos = 0;
    int newPos = encoder.getPosition();
    int delta = newPos - lastPos;
    lastPos = newPos;
    return delta;
}

bool okPressed() {
    static unsigned long lastPress = 0;
    if (digitalRead(ENC_BTN_PIN) == LOW && millis() - lastPress > 250) {
        lastPress = millis();
        return true;
    }
    return false;
}

bool backPressed() {
    static unsigned long lastPress = 0;
    if (digitalRead(BACK_BTN_PIN) == LOW && millis() - lastPress > 250) {
        lastPress = millis();
        return true;
    }
    return false;
}

void applyBrightness() {
    ledcWrite(0, cfg.brightness);
}

void saveConfig() {
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(500))) {
        JsonDocument doc;
        doc["themeIdx"] = cfg.themeIdx;
        doc["ledMode"] = cfg.ledMode;
        doc["brightness"] = cfg.brightness;
        doc["volume"] = cfg.volume;
        doc["wifiSsid"] = cfg.wifiSsid;
        doc["wifiPass"] = cfg.wifiPass;
        File f = SD.open("/media_config.json", FILE_WRITE);
        if (f) {
            serializeJsonPretty(doc, f);
            f.close();
        }
        xSemaphoreGive(spiMutex);
    }
}

void loadConfig() {
    if (SD.exists("/media_config.json")) {
        File f = SD.open("/media_config.json", FILE_READ);
        if (f) {
            JsonDocument doc;
            if (!deserializeJson(doc, f)) {
                cfg.themeIdx = doc["themeIdx"] | 0;
                cfg.ledMode = doc["ledMode"] | 1;
                cfg.brightness = doc["brightness"] | 220;
                cfg.volume = doc["volume"] | 14;
                cfg.wifiSsid = doc["wifiSsid"] | "";
                cfg.wifiPass = doc["wifiPass"] | "";
            }
            f.close();
        }
    }
}

void updateLeds() {
    static unsigned long lastLedMs = 0;
    static uint8_t hue = 0;
    if (millis() - lastLedMs < 30) return;
    lastLedMs = millis();

    Theme& t = themes[cfg.themeIdx];
    if (cfg.ledMode == 0) { // Off
        fill_solid(leds, NUM_LEDS, CRGB::Black);
    } else if (cfg.ledMode == 1) { // Solid
        fill_solid(leds, NUM_LEDS, CRGB(t.ledHex));
    } else if (cfg.ledMode == 2) { // Pulse
        uint8_t b = beatsin8(25, 20, 255);
        CRGB c = CRGB(t.ledHex);
        c.nscale8(b);
        fill_solid(leds, NUM_LEDS, c);
    } else if (cfg.ledMode == 3) { // Rainbow
        fill_rainbow(leds, NUM_LEDS, hue++, 32);
    } else if (cfg.ledMode == 4) { // Audio Reactive
        uint8_t level = audioActive ? random(40, 255) : 15;
        CRGB c = CRGB(t.ledHex);
        c.nscale8(level);
        fill_solid(leds, NUM_LEDS, c);
    }
    FastLED.show();
}

// --- AUDIO TASK ON CORE 0 ---
void audioTask(void* param) {
    while (true) {
        if (audioActive) {
            if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(50))) {
                audio.loop();
                xSemaphoreGive(spiMutex);
            }
        }
        vTaskDelay(1);
    }
}

void stopAudio() {
    audioActive = false;
    vTaskDelay(20);
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(200))) {
        audio.stopSong();
        xSemaphoreGive(spiMutex);
    }
}

void startSdAudio(const String& path) {
    stopAudio();
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(300))) {
        audio.setVolume(cfg.volume);
        if (audio.connecttoFS(SD, path.c_str())) {
            audioActive = true;
        }
        xSemaphoreGive(spiMutex);
    }
}

void startUrlAudio(const String& url) {
    stopAudio();
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(300))) {
        audio.setVolume(cfg.volume);
        if (audio.connecttohost(url.c_str())) {
            audioActive = true;
        }
        xSemaphoreGive(spiMutex);
    }
}

// --- JPEG CALLBACK ---
bool tft_output(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t* bitmap) {
    if (y >= tft.height()) return 0;
    tft.pushImage(x, y, w, h, bitmap);
    return 1;
}

// --- UI DRAWING ---
void drawHeader(const char* title) {
    Theme& t = themes[cfg.themeIdx];
    tft.fillScreen(t.bg);
    tft.fillRect(0, 0, 320, 26, t.primary);
    tft.setTextColor(TFT_BLACK, t.primary);
    tft.setTextSize(2);
    tft.setCursor(8, 5);
    tft.print(title);

    // Wi-Fi & BLE badges
    tft.setTextSize(1);
    tft.setCursor(245, 9);
    tft.print(WiFi.status() == WL_CONNECTED ? "WiFi " : "");
    tft.print(bleKeyboard.isConnected() ? "BLE" : "");
}

void drawList(const char* title, const std::vector<String>& items, int idx) {
    Theme& t = themes[cfg.themeIdx];
    drawHeader(title);
    if (items.empty()) {
        tft.setTextColor(TFT_WHITE, t.bg);
        tft.setTextSize(2);
        tft.setCursor(20, 75);
        tft.print("No files found!");
        return;
    }

    int maxVisible = 5;
    if (idx < scrollOffset) scrollOffset = idx;
    if (idx >= scrollOffset + maxVisible) scrollOffset = idx - maxVisible + 1;

    for (int i = 0; i < maxVisible; i++) {
        int itemIdx = scrollOffset + i;
        if (itemIdx >= (int)items.size()) break;
        int y = 32 + i * 26;
        if (itemIdx == idx) {
            tft.fillRoundRect(6, y, 308, 24, 4, t.primary);
            tft.setTextColor(TFT_BLACK, t.primary);
        } else {
            tft.drawRoundRect(6, y, 308, 24, 4, t.secondary);
            tft.setTextColor(TFT_WHITE, t.bg);
        }
        tft.setTextSize(2);
        tft.setCursor(14, y + 4);
        String label = items[itemIdx];
        if (label.length() > 23) label = label.substring(0, 22) + "~";
        tft.print(label);
    }
}

void scanDirectory(const char* dirPath, const char* ext1, const char* ext2) {
    fileList.clear();
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(500))) {
        File root = SD.open(dirPath);
        if (root && root.isDirectory()) {
            File file = root.openNextFile();
            while (file) {
                if (!file.isDirectory()) {
                    String name = String(file.name());
                    int slash = name.lastIndexOf('/');
                    if (slash >= 0) name = name.substring(slash + 1);
                    String lower = name;
                    lower.toLowerCase();
                    if (!name.startsWith(".") && (lower.endsWith(ext1) || (strlen(ext2) > 0 && lower.endsWith(ext2)))) {
                        fileList.push_back(name);
                    }
                }
                file = root.openNextFile();
            }
            root.close();
        }
        xSemaphoreGive(spiMutex);
    }
}

void loadStreams() {
    streamNames.clear();
    streamUrls.clear();
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(500))) {
        File f = SD.open("/streams.txt", FILE_READ);
        if (f) {
            while (f.available()) {
                String line = f.readStringUntil('\n');
                line.trim();
                if (line.length() == 0 || line.startsWith("#")) continue;
                int sep = line.indexOf('|');
                if (sep > 0) {
                    streamNames.push_back(line.substring(0, sep));
                    streamUrls.push_back(line.substring(sep + 1));
                }
            }
            f.close();
        }
        xSemaphoreGive(spiMutex);
    }
}

// --- MAIN MENU ---
const char* mainMenuItems[] = {
    "1. Videos & GIFs",
    "2. Music Player",
    "3. Online Radio/YT",
    "4. Android BLE Remote",
    "5. Settings (Bruce)"
};
const int MAIN_MENU_COUNT = 5;

void renderMainMenu() {
    std::vector<String> items;
    for (int i = 0; i < MAIN_MENU_COUNT; i++) items.push_back(mainMenuItems[i]);
    drawList("TEmbed MediaOS", items, menuIndex);
}

// --- VIDEO PLAYBACK (MJPEG STREAMING FROM SD) ---
bool openVideo(const String& path) {
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(500))) {
        if (mjpegFile) mjpegFile.close();
        mjpegFile = SD.open(path.c_str(), FILE_READ);
        bool ok = (bool)mjpegFile;
        xSemaphoreGive(spiMutex);
        return ok;
    }
    return false;
}

void playNextMjpegFrame() {
    if (!mjpegFile || !mjpegBuf) return;
    if (millis() - lastFrameMs < (1000 / targetFps)) return;
    lastFrameMs = millis();

    size_t frameLen = 0;
    if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(100))) {
        if (!mjpegFile.available()) {
            mjpegFile.seek(0); // Loop video/GIF automatically
        }
        // Scan for JPEG SOI (0xFF 0xD8) and EOI (0xFF 0xD9)
        bool foundStart = false;
        int prev = -1;
        while (mjpegFile.available() && frameLen < MJPEG_BUF_SIZE - 2) {
            int b = mjpegFile.read();
            if (b < 0) break;
            if (!foundStart) {
                if (prev == 0xFF && b == 0xD8) {
                    mjpegBuf[0] = 0xFF;
                    mjpegBuf[1] = 0xD8;
                    frameLen = 2;
                    foundStart = true;
                }
            } else {
                mjpegBuf[frameLen++] = (uint8_t)b;
                if (prev == 0xFF && b == 0xD9) {
                    break;
                }
            }
            prev = b;
        }
        xSemaphoreGive(spiMutex);
    }

    if (frameLen > 10) {
        TJpgDec.drawJpg(0, 0, mjpegBuf, frameLen);
    }
}

// --- MUSIC / ONLINE PLAYER SCREEN ---
void renderPlayerScreen(const char* modeTitle, const String& track) {
    Theme& t = themes[cfg.themeIdx];
    drawHeader(modeTitle);
    tft.setTextColor(TFT_WHITE, t.bg);
    tft.setTextSize(2);
    tft.setCursor(10, 36);
    String title = track;
    if (title.length() > 24) title = title.substring(0, 23) + "~";
    tft.print(title);

    // Equalizer bars
    for (int i = 0; i < 16; i++) {
        int h = audioActive ? random(8, 65) : 6;
        tft.fillRect(12 + i * 19, 135 - h, 14, h, t.primary);
    }

    // Volume bar
    tft.setTextSize(1);
    tft.setCursor(10, 150);
    tft.printf("VOL: %d/21  |  OK: Next  |  BACK: Exit", cfg.volume);
}

// --- BLE REMOTE SCREEN ---
void renderBleRemote() {
    Theme& t = themes[cfg.themeIdx];
    drawHeader("Android BLE Remote");
    tft.setTextSize(2);
    if (!bleKeyboard.isConnected()) {
        tft.setTextColor(TFT_YELLOW, t.bg);
        tft.setCursor(15, 50);
        tft.print("Pair on Android:");
        tft.setTextColor(t.primary, t.bg);
        tft.setCursor(15, 80);
        tft.print("TEmbed MediaOS");
        tft.setTextSize(1);
        tft.setTextColor(TFT_LIGHTGREY, t.bg);
        tft.setCursor(15, 115);
        tft.print("Open Bluetooth settings on phone");
    } else {
        tft.setTextColor(TFT_GREEN, t.bg);
        tft.setCursor(15, 42);
        tft.print("Connected to Android!");
        tft.setTextColor(TFT_WHITE, t.bg);
        tft.setCursor(15, 75);
        tft.print("OK Click : Play / Pause");
        tft.setCursor(15, 102);
        tft.print("Rotate   : Next / Prev Track");
        tft.setCursor(15, 129);
        tft.print("BACK     : Exit Remote");
    }
}

// --- ON-SCREEN KEYBOARD FOR WI-FI PASSWORD ---
String kbInput = "";
int kbCursor = 0;
const char* kbChars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!@#$%^&*_-+=.?/<DEL><OK>";

void renderKeyboard(const String& ssid) {
    Theme& t = themes[cfg.themeIdx];
    drawHeader(("WiFi: " + ssid).c_str());

    tft.drawRect(8, 30, 304, 24, t.primary);
    tft.setTextColor(TFT_WHITE, t.bg);
    tft.setTextSize(2);
    tft.setCursor(12, 34);
    tft.print(kbInput);

    // Draw character grid (13 cols x 6 rows)
    const char* singleChars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!@#$%^&*_-+=.?/";
    int totalChars = strlen(singleChars); // 77 chars + 2 actions = 79
    int cols = 13;
    for (int i = 0; i < totalChars + 2; i++) {
        int r = i / cols;
        int c = i % cols;
        int x = 8 + c * 23;
        int y = 60 + r * 18;
        bool sel = (i == kbCursor);
        if (sel) {
            tft.fillRect(x, y, 22, 17, t.primary);
            tft.setTextColor(TFT_BLACK, t.primary);
        } else {
            tft.setTextColor(TFT_WHITE, t.bg);
        }
        tft.setTextSize(1);
        tft.setCursor(x + 4, y + 5);
        if (i < totalChars) {
            tft.print(singleChars[i]);
        } else if (i == totalChars) {
            tft.print("<-");
        } else {
            tft.print("OK");
        }
    }
}

// --- SETTINGS ---
void renderSettings(int idx) {
    std::vector<String> sItems;
    sItems.push_back("Theme: " + String(themes[cfg.themeIdx].name));
    sItems.push_back("LED: " + String(ledModes[cfg.ledMode]));
    sItems.push_back("Brightness: " + String(map(cfg.brightness, 20, 255, 10, 100)) + "%");
    sItems.push_back("Wi-Fi Scan & Connect");
    sItems.push_back("Save & Back");
    drawList("Settings (Bruce)", sItems, idx);
}

void connectWifi() {
    if (cfg.wifiSsid.length() == 0) return;
    WiFi.mode(WIFI_STA);
    WiFi.begin(cfg.wifiSsid.c_str(), cfg.wifiPass.c_str());
}

void setup() {
    Serial.begin(115200);

    // 1. Power On Peripherals
    pinMode(PIN_POWER_ON, OUTPUT);
    digitalWrite(PIN_POWER_ON, HIGH);
    delay(100);

    // 2. Deselect SPI Chip Selects before SPI.begin
    pinMode(41, OUTPUT);
    digitalWrite(41, HIGH);
    pinMode(SD_CS_PIN, OUTPUT);
    digitalWrite(SD_CS_PIN, HIGH);

    // 3. Controls
    pinMode(ENC_BTN_PIN, INPUT_PULLUP);
    pinMode(BACK_BTN_PIN, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(ENC_A_PIN), checkPosition, CHANGE);
    attachInterrupt(digitalPinToInterrupt(ENC_B_PIN), checkPosition, CHANGE);

    // 4. Backlight PWM
    ledcSetup(0, 5000, 8);
    ledcAttachPin(TFT_BL_PIN, 0);
    ledcWrite(0, cfg.brightness);

    // 5. SPI & Display
    SPI.begin(SPI_SCK_PIN, SPI_MISO_PIN, SPI_MOSI_PIN);
    spiMutex = xSemaphoreCreateMutex();

    tft.init();
    tft.setRotation(1);
    tft.fillScreen(TFT_BLACK);

    // 6. SD Card
    if (!SD.begin(SD_CS_PIN, SPI, 20000000)) {
        tft.setTextColor(TFT_RED, TFT_BLACK);
        tft.setTextSize(2);
        tft.setCursor(20, 70);
        tft.print("SD Card Error!");
        delay(2000);
    } else {
        loadConfig();
        applyBrightness();
    }

    // 7. PSRAM MJPEG Buffer & Decoder
    mjpegBuf = (uint8_t*)ps_malloc(MJPEG_BUF_SIZE);
    TJpgDec.setJpgScale(1);
    TJpgDec.setSwapBytes(true);
    TJpgDec.setCallback(tft_output);

    // 8. RGB LEDs
    FastLED.addLeds<WS2812, LED_DATA_PIN, GRB>(leds, NUM_LEDS);
    FastLED.setBrightness(100);

    // 9. I2S Audio
    audio.setPinout(I2S_BCLK_PIN, I2S_LRC_PIN, I2S_DOUT_PIN);
    audio.setVolume(cfg.volume);
    xTaskCreatePinnedToCore(audioTask, "AudioTask", 8192, NULL, 2, NULL, 0);

    // 10. BLE & Wi-Fi
    bleKeyboard.begin();
    connectWifi();

    renderMainMenu();
}

void loop() {
    updateLeds();
    int delta = readEncoderDelta();
    bool ok = okPressed();
    bool back = backPressed();

    switch (currentState) {
        case STATE_MAIN_MENU: {
            if (delta != 0) {
                menuIndex = (menuIndex + delta + MAIN_MENU_COUNT) % MAIN_MENU_COUNT;
                renderMainMenu();
            }
            if (ok) {
                listIndex = 0;
                scrollOffset = 0;
                if (menuIndex == 0) {
                    scanDirectory("/videos", ".mjpeg", ".mjpg");
                    currentState = STATE_VIDEO_LIST;
                    drawList("Videos & GIFs", fileList, listIndex);
                } else if (menuIndex == 1) {
                    scanDirectory("/music", ".mp3", ".wav");
                    currentState = STATE_MUSIC_LIST;
                    drawList("Music (/music)", fileList, listIndex);
                } else if (menuIndex == 2) {
                    loadStreams();
                    currentState = STATE_ONLINE_LIST;
                    drawList("Online Streams", streamNames, listIndex);
                } else if (menuIndex == 3) {
                    currentState = STATE_BLE_REMOTE;
                    renderBleRemote();
                } else if (menuIndex == 4) {
                    currentState = STATE_SETTINGS;
                    renderSettings(listIndex);
                }
            }
            break;
        }

        case STATE_VIDEO_LIST: {
            if (back) {
                currentState = STATE_MAIN_MENU;
                renderMainMenu();
                break;
            }
            if (delta != 0 && !fileList.empty()) {
                listIndex = (listIndex + delta + fileList.size()) % fileList.size();
                drawList("Videos & GIFs", fileList, listIndex);
            }
            if (ok && !fileList.empty()) {
                selectedVideoPath = "/videos/" + fileList[listIndex];
                videoAudioMode = 0;
                currentState = STATE_VIDEO_AUDIO_CHOICE;
                std::vector<String> opts = {"1. Original Sound", "2. Custom MP3 (/music)", "3. Mute (No Sound)"};
                drawList("Select Video Audio", opts, videoAudioMode);
            }
            break;
        }

        case STATE_VIDEO_AUDIO_CHOICE: {
            if (back) {
                currentState = STATE_VIDEO_LIST;
                scanDirectory("/videos", ".mjpeg", ".mjpg");
                drawList("Videos & GIFs", fileList, listIndex);
                break;
            }
            std::vector<String> opts = {"1. Original Sound", "2. Custom MP3 (/music)", "3. Mute (No Sound)"};
            if (delta != 0) {
                videoAudioMode = (videoAudioMode + delta + 3) % 3;
                drawList("Select Video Audio", opts, videoAudioMode);
            }
            if (ok) {
                if (videoAudioMode == 0) {
                    // Original Sound: same base name with .mp3 or .wav
                    String base = selectedVideoPath.substring(0, selectedVideoPath.lastIndexOf('.'));
                    if (SD.exists(base + ".mp3")) startSdAudio(base + ".mp3");
                    else if (SD.exists(base + ".wav")) startSdAudio(base + ".wav");
                    if (openVideo(selectedVideoPath)) {
                        tft.fillScreen(TFT_BLACK);
                        currentState = STATE_VIDEO_PLAYING;
                    }
                } else if (videoAudioMode == 1) {
                    scanDirectory("/music", ".mp3", ".wav");
                    listIndex = 0;
                    scrollOffset = 0;
                    currentState = STATE_VIDEO_CUSTOM_MP3_LIST;
                    drawList("Pick Background MP3", fileList, listIndex);
                } else {
                    stopAudio();
                    if (openVideo(selectedVideoPath)) {
                        tft.fillScreen(TFT_BLACK);
                        currentState = STATE_VIDEO_PLAYING;
                    }
                }
            }
            break;
        }

        case STATE_VIDEO_CUSTOM_MP3_LIST: {
            if (back) {
                currentState = STATE_VIDEO_AUDIO_CHOICE;
                std::vector<String> opts = {"1. Original Sound", "2. Custom MP3 (/music)", "3. Mute (No Sound)"};
                drawList("Select Video Audio", opts, videoAudioMode);
                break;
            }
            if (delta != 0 && !fileList.empty()) {
                listIndex = (listIndex + delta + fileList.size()) % fileList.size();
                drawList("Pick Background MP3", fileList, listIndex);
            }
            if (ok && !fileList.empty()) {
                startSdAudio("/music/" + fileList[listIndex]);
                if (openVideo(selectedVideoPath)) {
                    tft.fillScreen(TFT_BLACK);
                    currentState = STATE_VIDEO_PLAYING;
                }
            }
            break;
        }

        case STATE_VIDEO_PLAYING: {
            playNextMjpegFrame();
            if (delta != 0) {
                cfg.volume = constrain(cfg.volume + delta, 0, 21);
                audio.setVolume(cfg.volume);
            }
            if (back) {
                stopAudio();
                if (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(200))) {
                    if (mjpegFile) mjpegFile.close();
                    xSemaphoreGive(spiMutex);
                }
                scanDirectory("/videos", ".mjpeg", ".mjpg");
                listIndex = 0;
                currentState = STATE_VIDEO_LIST;
                drawList("Videos & GIFs", fileList, listIndex);
            }
            break;
        }

        case STATE_MUSIC_LIST: {
            if (back) {
                currentState = STATE_MAIN_MENU;
                renderMainMenu();
                break;
            }
            if (delta != 0 && !fileList.empty()) {
                listIndex = (listIndex + delta + fileList.size()) % fileList.size();
                drawList("Music (/music)", fileList, listIndex);
            }
            if (ok && !fileList.empty()) {
                currentTrackTitle = fileList[listIndex];
                startSdAudio("/music/" + currentTrackTitle);
                currentState = STATE_MUSIC_PLAYING;
                renderPlayerScreen("Music Player", currentTrackTitle);
            }
            break;
        }

        case STATE_MUSIC_PLAYING: {
            static unsigned long lastUiMs = 0;
            if (millis() - lastUiMs > 150) {
                lastUiMs = millis();
                renderPlayerScreen("Music Player", currentTrackTitle);
            }
            if (delta != 0) {
                cfg.volume = constrain(cfg.volume + delta, 0, 21);
                audio.setVolume(cfg.volume);
            }
            if (ok && !fileList.empty()) {
                listIndex = (listIndex + 1) % fileList.size();
                currentTrackTitle = fileList[listIndex];
                startSdAudio("/music/" + currentTrackTitle);
            }
            if (back) {
                stopAudio();
                currentState = STATE_MUSIC_LIST;
                drawList("Music (/music)", fileList, listIndex);
            }
            break;
        }

        case STATE_ONLINE_LIST: {
            if (back) {
                currentState = STATE_MAIN_MENU;
                renderMainMenu();
                break;
            }
            if (delta != 0 && !streamNames.empty()) {
                listIndex = (listIndex + delta + streamNames.size()) % streamNames.size();
                drawList("Online Streams", streamNames, listIndex);
            }
            if (ok && !streamUrls.empty()) {
                if (WiFi.status() != WL_CONNECTED) {
                    drawHeader("Wi-Fi Not Connected!");
                    tft.setTextColor(TFT_YELLOW, TFT_BLACK);
                    tft.setTextSize(2);
                    tft.setCursor(15, 65);
                    tft.print("Connect Wi-Fi in");
                    tft.setCursor(15, 90);
                    tft.print("Settings first!");
                    delay(1800);
                    drawList("Online Streams", streamNames, listIndex);
                } else {
                    currentTrackTitle = streamNames[listIndex];
                    startUrlAudio(streamUrls[listIndex]);
                    currentState = STATE_ONLINE_PLAYING;
                    renderPlayerScreen("Online Stream", currentTrackTitle);
                }
            }
            break;
        }

        case STATE_ONLINE_PLAYING: {
            static unsigned long lastUiMs = 0;
            if (millis() - lastUiMs > 150) {
                lastUiMs = millis();
                renderPlayerScreen("Online Stream", currentTrackTitle);
            }
            if (delta != 0) {
                cfg.volume = constrain(cfg.volume + delta, 0, 21);
                audio.setVolume(cfg.volume);
            }
            if (ok && !streamUrls.empty()) {
                listIndex = (listIndex + 1) % streamUrls.size();
                currentTrackTitle = streamNames[listIndex];
                startUrlAudio(streamUrls[listIndex]);
            }
            if (back) {
                stopAudio();
                currentState = STATE_ONLINE_LIST;
                drawList("Online Streams", streamNames, listIndex);
            }
            break;
        }

        case STATE_BLE_REMOTE: {
            static bool lastConn = false;
            if (bleKeyboard.isConnected() != lastConn) {
                lastConn = bleKeyboard.isConnected();
                renderBleRemote();
            }
            if (bleKeyboard.isConnected()) {
                if (ok) {
                    bleKeyboard.write(KEY_MEDIA_PLAY_PAUSE);
                }
                if (delta > 0) {
                    bleKeyboard.write(KEY_MEDIA_NEXT_TRACK);
                } else if (delta < 0) {
                    bleKeyboard.write(KEY_MEDIA_PREVIOUS_TRACK);
                }
            }
            if (back) {
                currentState = STATE_MAIN_MENU;
                renderMainMenu();
            }
            break;
        }

        case STATE_SETTINGS: {
            if (back) {
                saveConfig();
                currentState = STATE_MAIN_MENU;
                renderMainMenu();
                break;
            }
            if (delta != 0) {
                listIndex = (listIndex + delta + 5) % 5;
                renderSettings(listIndex);
            }
            if (ok) {
                if (listIndex == 0) {
                    cfg.themeIdx = (cfg.themeIdx + 1) % NUM_THEMES;
                    renderSettings(listIndex);
                } else if (listIndex == 1) {
                    cfg.ledMode = (cfg.ledMode + 1) % NUM_LED_MODES;
                    renderSettings(listIndex);
                } else if (listIndex == 2) {
                    cfg.brightness += 45;
                    if (cfg.brightness > 255) cfg.brightness = 40;
                    applyBrightness();
                    renderSettings(listIndex);
                } else if (listIndex == 3) {
                    drawHeader("Scanning Wi-Fi...");
                    wifiNetworks.clear();
                    int n = WiFi.scanNetworks();
                    for (int i = 0; i < n; i++) {
                        wifiNetworks.push_back(WiFi.SSID(i));
                    }
                    listIndex = 0;
                    scrollOffset = 0;
                    currentState = STATE_WIFI_SCAN;
                    drawList("Select Wi-Fi", wifiNetworks, listIndex);
                } else if (listIndex == 4) {
                    saveConfig();
                    currentState = STATE_MAIN_MENU;
                    renderMainMenu();
                }
            }
            break;
        }

        case STATE_WIFI_SCAN: {
            if (back) {
                listIndex = 3;
                currentState = STATE_SETTINGS;
                renderSettings(listIndex);
                break;
            }
            if (delta != 0 && !wifiNetworks.empty()) {
                listIndex = (listIndex + delta + wifiNetworks.size()) % wifiNetworks.size();
                drawList("Select Wi-Fi", wifiNetworks, listIndex);
            }
            if (ok && !wifiNetworks.empty()) {
                cfg.wifiSsid = wifiNetworks[listIndex];
                kbInput = "";
                kbCursor = 0;
                currentState = STATE_WIFI_KEYBOARD;
                renderKeyboard(cfg.wifiSsid);
            }
            break;
        }

        case STATE_WIFI_KEYBOARD: {
            const char* singleChars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!@#$%^&*_-+=.?/";
            int totalChars = strlen(singleChars);
            int maxItems = totalChars + 2;

            if (back) {
                currentState = STATE_WIFI_SCAN;
                drawList("Select Wi-Fi", wifiNetworks, listIndex);
                break;
            }
            if (delta != 0) {
                kbCursor = (kbCursor + delta + maxItems) % maxItems;
                renderKeyboard(cfg.wifiSsid);
            }
            if (ok) {
                if (kbCursor < totalChars) {
                    kbInput += singleChars[kbCursor];
                    renderKeyboard(cfg.wifiSsid);
                } else if (kbCursor == totalChars) {
                    if (kbInput.length() > 0) kbInput.remove(kbInput.length() - 1);
                    renderKeyboard(cfg.wifiSsid);
                } else {
                    cfg.wifiPass = kbInput;
                    saveConfig();
                    connectWifi();
                    drawHeader("Connecting Wi-Fi...");
                    delay(1500);
                    listIndex = 0;
                    currentState = STATE_SETTINGS;
                    renderSettings(listIndex);
                }
            }
            break;
        }
    }
}
