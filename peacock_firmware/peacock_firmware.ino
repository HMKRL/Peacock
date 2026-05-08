/*
 * Peacock Fan Light Controller (Arduino Pro Micro - ATmega32U4)
 * - TDM (Time-Division Multiplexing) for multi-color 8 strips.
 * - WebUSB support for configuration via browser.
 * - EEPROM storage: 8 Palette colors (with names) + 4 Profiles.
 */

#include <WebUSB.h>
#include <EEPROM.h>
// #include <avr/wdt.h> // Uncomment for WDT hardware reset

// --- PIN DEFINITIONS ---
const uint8_t PIN_PWM_R = 5;
const uint8_t PIN_PWM_G = 3;
const uint8_t PIN_PWM_B = 6;

const uint8_t NUM_STRIPS = 8;
const uint8_t stripPins[NUM_STRIPS] = {10, 16, 14, 15, 18, 19, 20, 21};

const uint8_t PIN_SW_STROBE = 8;
const uint8_t PIN_SW_MODE = 7;
const uint8_t PIN_SW_PREV = 4;
const uint8_t PIN_SW_NEXT = 2;
const uint8_t PIN_POT_WIPER = A9;

// --- EEPROM SETTINGS ---
// Memory map calculation:
// Magic Byte: 1 byte (Addr 0)
// Palette: 16 colors * (3 RGB + 13 chars for name + 1 isDefined) = 272 bytes (Addr 1 - 272)
// Profiles: 8 profiles * (8 strips group idx + 8 group palette idx + 1 isDefined + 17 chars name) = 272 bytes (Addr 300 - 571)
// MiscConfig: 3 bytes (Addr 600 - 602)
// Total = 548 bytes (ATmega32U4 has 1KB EEPROM)

const int EEPROM_ADDR_MAGIC = 0;
const uint8_t EEPROM_MAGIC_BYTE = 0xAE; // Changed to trigger re-init
const int EEPROM_ADDR_PALETTE = 1;
const int EEPROM_ADDR_PROFILES = 300;
const int EEPROM_ADDR_MISC = 600;

const uint8_t NUM_PALETTE = 16;
const uint8_t NUM_PROFILES = 8;
const uint8_t NAME_LEN = 13; // 12 chars + null terminator
const uint8_t PRF_NAME_LEN = 17; // 16 chars + null terminator

// --- DATA STRUCTURES ---
struct PaletteColor {
  uint8_t r, g, b;
  char name[NAME_LEN];
  uint8_t isDefined; // 1 = defined, 0 = undefined
};

struct Profile {
  uint8_t stripGroups[NUM_STRIPS]; // Which group (0-7) each strip belongs to
  uint8_t groupColors[NUM_STRIPS]; // Which palette index (0-15) each group uses
  uint8_t isDefined;               // 1 = defined, 0 = undefined
  char name[PRF_NAME_LEN];
};

// --- GLOBAL STATE ---
bool configMode = false;
PaletteColor palette[NUM_PALETTE];
Profile profiles[NUM_PROFILES];
bool verboseDebug = true; // Added verbose flag

// Runtime variables
uint8_t currentProfileIdx = 0;
uint8_t currentMode = 0; // 0: Solid, 1: Wiper
unsigned long lastDebounceTime = 0;
uint8_t lastModeState = HIGH;
uint8_t lastPrevState = HIGH;
uint8_t lastNextState = HIGH;
uint8_t lastStrobeState = HIGH;
bool hardwareStrobeActive = false;
bool isPreviewingPalette = false; // true = palette preview, false = profile preview (TDM)
uint8_t prv_r = 0, prv_g = 0, prv_b = 0; // For software PWM preview
bool isPreviewingStrobe = false;
unsigned long lastProfileSwitchTime = 0;
bool pendingProfileSave = false;

struct MiscConfig {
  uint8_t strobeFreq;     // Hz
  uint8_t strobeDuty;     // %
  uint8_t defaultProfile; // 0-8
  uint8_t defaultPalette; // 0-15
  uint8_t useProfile;     // 1 = profile, 0 = palette
  uint8_t defaultMode;    // 0 = Solid, 1-5 = Animation
  uint8_t defaultStrobe;  // 1 = ON, 0 = OFF
  uint8_t lastAnimMode;   // 1-5
} miscConfig;

#define SAVE_DELAY 1500

enum SelectionState {
  SEL_NONE = 0,
  SEL_PROFILE = 1,
  SEL_PALETTE = 2
};
SelectionState currentSelectionState = SEL_NONE;
unsigned long lastSelectionTime = 0;
uint8_t currentPaletteIdx = 0;
bool useProfileCurrent = true;

bool pendingStateSave = false;
unsigned long lastStateChangeTime = 0;

// Setup WebUSB
WebUSB WebUSBSerial(1 /* https:// */, "hmkrl.github.io/ota");

// --- HELPER FUNCTIONS ---

void loadFromEEPROM() {
  if (EEPROM.read(EEPROM_ADDR_MAGIC) != EEPROM_MAGIC_BYTE) {
    // Initialize default values
    for (uint8_t i = 0; i < NUM_PALETTE; i++) {
      palette[i].r = (i == 0) ? 255 : 0;
      palette[i].g = (i == 1) ? 255 : 0;
      palette[i].b = (i == 2) ? 255 : 0;
      sprintf(palette[i].name, "Color%d", i);
      palette[i].isDefined = (i < 8) ? 1 : 0; // Default first 8 defined
    }
    for (uint8_t p = 0; p < NUM_PROFILES; p++) {
      for (uint8_t s = 0; s < NUM_STRIPS; s++) {
        profiles[p].stripGroups[s] = s;
        profiles[p].groupColors[s] = s % 8;
      }
      profiles[p].isDefined = (p == 0) ? 1 : 0; // Default only profile 0 defined
      sprintf(profiles[p].name, "Profile %d", p);
    }
    miscConfig.strobeFreq = 20;
    miscConfig.strobeDuty = 60;
    miscConfig.defaultProfile = 0;
    miscConfig.defaultPalette = 0;
    miscConfig.useProfile = 1;
    miscConfig.defaultMode = 0;
    miscConfig.defaultStrobe = 0;
    miscConfig.lastAnimMode = 1;
    saveToEEPROM();
  } else {
    EEPROM.get(EEPROM_ADDR_PALETTE, palette);
    EEPROM.get(EEPROM_ADDR_PROFILES, profiles);
    EEPROM.get(EEPROM_ADDR_MISC, miscConfig);
    if (miscConfig.strobeFreq == 0 || miscConfig.strobeFreq > 100 || miscConfig.strobeDuty == 0 || miscConfig.strobeDuty > 100 || miscConfig.defaultProfile > NUM_PROFILES) {
      miscConfig.strobeFreq = 20;
      miscConfig.strobeDuty = 60;
      miscConfig.defaultProfile = 0;
      miscConfig.defaultPalette = 0;
      miscConfig.useProfile = 1;
      miscConfig.defaultMode = 0;
      miscConfig.defaultStrobe = 0;
      miscConfig.lastAnimMode = 1;
    }
    if (miscConfig.defaultMode == 255) miscConfig.defaultMode = 0;
    if (miscConfig.defaultStrobe == 255) miscConfig.defaultStrobe = 0;
    if (miscConfig.lastAnimMode == 255 || miscConfig.lastAnimMode == 0 || miscConfig.lastAnimMode > 5) miscConfig.lastAnimMode = 1;
  }
}

void saveToEEPROM() {
  EEPROM.write(EEPROM_ADDR_MAGIC, EEPROM_MAGIC_BYTE);
  EEPROM.put(EEPROM_ADDR_PALETTE, palette);
  EEPROM.put(EEPROM_ADDR_PROFILES, profiles);
  EEPROM.put(EEPROM_ADDR_MISC, miscConfig);
}

void parseHexColor(String hexStr, uint8_t* r, uint8_t* g, uint8_t* b) {
  long number = strtol(hexStr.c_str(), NULL, 16);
  *r = number >> 16;
  *g = number >> 8 & 0xFF;
  *b = number & 0xFF;
}

// Helper function for dual debug output
void logDebug(String msg) {
  if (!verboseDebug) return;
  String out = "DBG:" + msg;
  WebUSBSerial.println(out);
  WebUSBSerial.flush();
  if (Serial) {
    Serial.println(out);
  }
}

// Format: PAL:idx,r,g,b,name,isDef
void sendPaletteToWeb() {
  for (uint8_t i = 0; i < NUM_PALETTE; i++) {
    WebUSBSerial.print("PAL:");
    WebUSBSerial.print(i);
    WebUSBSerial.print(",");
    char hex[7];
    sprintf(hex, "%02X%02X%02X", palette[i].r, palette[i].g, palette[i].b);
    WebUSBSerial.print(hex);
    WebUSBSerial.print(",");
    WebUSBSerial.print(palette[i].name);
    WebUSBSerial.print(",");
    WebUSBSerial.print(palette[i].isDefined);
    WebUSBSerial.print("\n");
  }
  WebUSBSerial.flush();
}

// Format: PRF:pIdx:isDef:name:g1,g2..g8|c1,c2..c8
void sendProfileToWeb(uint8_t pIdx) {
  WebUSBSerial.print("PRF:");
  WebUSBSerial.print(pIdx);
  WebUSBSerial.print(":");
  WebUSBSerial.print(profiles[pIdx].isDefined);
  WebUSBSerial.print(":");
  WebUSBSerial.print(profiles[pIdx].name);
  WebUSBSerial.print(":");
  for (uint8_t i = 0; i < NUM_STRIPS; i++) {
    WebUSBSerial.print(profiles[pIdx].stripGroups[i]);
    if (i < NUM_STRIPS - 1) WebUSBSerial.print(",");
  }
  WebUSBSerial.print("|");
  for (uint8_t i = 0; i < NUM_STRIPS; i++) {
    WebUSBSerial.print(profiles[pIdx].groupColors[i]);
    if (i < NUM_STRIPS - 1) WebUSBSerial.print(",");
  }
  WebUSBSerial.print("\n");
  WebUSBSerial.flush();
}

void sendMiscToWeb() {
  String msg = "MSC:" + String(miscConfig.strobeFreq) + "," + String(miscConfig.strobeDuty) + "," + String(miscConfig.defaultProfile) + "," + String(miscConfig.defaultPalette) + "," + String(miscConfig.useProfile);
  WebUSBSerial.println(msg);
  WebUSBSerial.flush();
}

// --- CORE LOGIC ---

void setup() {
  Serial.begin(115200); // Initialize Hardware Serial for monitor output
  //while(!Serial);
  
  pinMode(PIN_PWM_R, OUTPUT);
  pinMode(PIN_PWM_G, OUTPUT);
  pinMode(PIN_PWM_B, OUTPUT);
  
  for (uint8_t i = 0; i < NUM_STRIPS; i++) {
    pinMode(stripPins[i], OUTPUT);
    digitalWrite(stripPins[i], LOW);
  }

  pinMode(PIN_SW_STROBE, INPUT_PULLUP);
  pinMode(PIN_SW_MODE, INPUT_PULLUP);
  pinMode(PIN_SW_PREV, INPUT_PULLUP);
  pinMode(PIN_SW_NEXT, INPUT_PULLUP);
  
  loadFromEEPROM();
  currentProfileIdx = miscConfig.defaultProfile;
  currentPaletteIdx = miscConfig.defaultPalette;
  useProfileCurrent = (miscConfig.useProfile == 1);
  currentMode = miscConfig.defaultMode;
  hardwareStrobeActive = (miscConfig.defaultStrobe == 1);

  if (digitalRead(PIN_SW_MODE) == LOW) {
    configMode = true;
    while (!WebUSBSerial);
    WebUSBSerial.begin(115200);
  }
}

// Fast port manipulation for strip pins {10, 16, 14, 15, 18, 19, 20, 21}
void setStrips(uint8_t mask) {
  // Clear all strips first (PB6, PB2, PB3, PB1, PF7, PF6, PF5, PF4)
  PORTB &= ~((1<<6) | (1<<2) | (1<<3) | (1<<1));
  PORTF &= ~((1<<7) | (1<<6) | (1<<5) | (1<<4));
  
  // Set active strips
  if (mask & (1<<0)) PORTB |= (1<<6); // Pin 10
  if (mask & (1<<1)) PORTB |= (1<<2); // Pin 16
  if (mask & (1<<2)) PORTB |= (1<<3); // Pin 14
  if (mask & (1<<3)) PORTB |= (1<<1); // Pin 15
  if (mask & (1<<4)) PORTF |= (1<<7); // Pin 18 (A0)
  if (mask & (1<<5)) PORTF |= (1<<6); // Pin 19 (A1)
  if (mask & (1<<6)) PORTF |= (1<<5); // Pin 20 (A2)
  if (mask & (1<<7)) PORTF |= (1<<4); // Pin 21 (A3)
}

// Software PWM Routine (255 steps)
void runSoftwarePWM(uint8_t r, uint8_t g, uint8_t b, uint16_t duration_us) {
  // 1 cycle of 255 steps takes approx 255 * 5us = 1275us
  uint16_t cycles = duration_us / 1275;
  if (cycles == 0) cycles = 1;
  
  for (uint16_t c = 0; c < cycles; c++) {
    for (uint16_t step = 0; step < 255; step++) {
      if (r > step) PORTC |= (1 << 6); else PORTC &= ~(1 << 6); // Pin 5 (R)
      if (g > step) PORTD |= (1 << 0); else PORTD &= ~(1 << 0); // Pin 3 (G)
      if (b > step) PORTD |= (1 << 7); else PORTD &= ~(1 << 7); // Pin 6 (B)
      delayMicroseconds(2);
    }
  }
  
  PORTD &= ~(1 << 0);
  PORTC &= ~(1 << 6);
  PORTD &= ~(1 << 7);
}

// TDM Routine
void runTDM(bool strobeMaskActive, uint8_t wiperMask, uint8_t targetProfile) {
  if (!strobeMaskActive) {
    setStrips(0);
    runSoftwarePWM(0, 0, 0, 2550);
    return;
  }

  uint8_t r_rb = 0, g_rb = 0, b_rb = 0;
  bool isPaletteColor = false;
  if (!useProfileCurrent) {
    if (currentPaletteIdx < NUM_PALETTE) {
      r_rb = palette[currentPaletteIdx].r;
      g_rb = palette[currentPaletteIdx].g;
      b_rb = palette[currentPaletteIdx].b;
      isPaletteColor = true;
    }
  }
  else if (targetProfile == NUM_PROFILES) {
    isPaletteColor = true;
    static float rainbowStepFloat = 0;
    static unsigned long lastRainbowUpdate = 0;
    unsigned long m = millis();
    if (lastRainbowUpdate == 0) lastRainbowUpdate = m;
    unsigned long dt = m - lastRainbowUpdate;
    lastRainbowUpdate = m;
    
    uint32_t cycleTimeMs = map(analogRead(PIN_POT_WIPER), 0, 1023, 10000, 500); 
    rainbowStepFloat += (1536.0 / cycleTimeMs) * dt;
    if (rainbowStepFloat >= 1536.0) rainbowStepFloat -= 1536.0;
    
    uint16_t rainbowStep = (uint16_t)rainbowStepFloat;
    uint8_t phase = rainbowStep / 256;
    uint8_t val = rainbowStep % 256;
    switch(phase) {
      case 0: r_rb = 255; g_rb = val; b_rb = 0; break;
      case 1: r_rb = 255 - val; g_rb = 255; b_rb = 0; break;
      case 2: r_rb = 0; g_rb = 255; b_rb = val; break;
      case 3: r_rb = 0; g_rb = 255 - val; b_rb = 255; break;
      case 4: r_rb = val; g_rb = 0; b_rb = 255; break;
      case 5: r_rb = 255; g_rb = 0; b_rb = 255 - val; break;
    }
  }

  for (uint8_t g = 0; g < NUM_STRIPS; g++) {
    bool groupHasStrips = false;
    uint8_t activeStrips = 0;
    
    for (uint8_t s = 0; s < NUM_STRIPS; s++) {
      if (!useProfileCurrent || targetProfile == NUM_PROFILES || profiles[targetProfile].stripGroups[s] == g) {
        if (bitRead(wiperMask, s)) {
          bitSet(activeStrips, s);
          groupHasStrips = true;
        }
      }
    }

    if (groupHasStrips) {
      setStrips(activeStrips);
      if (isPaletteColor) {
        runSoftwarePWM(r_rb, g_rb, b_rb, 2550);
        break; // Palette applies to all active strips uniformly, break out of group loop early
      } else {
        uint8_t palIdx = profiles[targetProfile].groupColors[g];
        if (palIdx < NUM_PALETTE) {
          runSoftwarePWM(palette[palIdx].r, palette[palIdx].g, palette[palIdx].b, 2550);
        } else {
          runSoftwarePWM(0, 0, 0, 2550);
        }
      }
    }
  }
  setStrips(0); // Clean up at the end of cycle
}

void processWebUSBCommand(String cmd) {
  cmd.trim();
  
  // Echo all incoming commands to Serial if verbose is enabled
  //if (verboseDebug && Serial) {
    Serial.println("RX_CMD: " + cmd);
  //}
  
  if (cmd == "GET_ALL") {
    sendPaletteToWeb();
    delay(50); // Small delay to prevent buffer overflow
    for(uint8_t i=0; i<NUM_PROFILES; i++) {
        sendProfileToWeb(i);
        delay(20);
    }
    sendMiscToWeb();
  } 
  else if (cmd.startsWith("PRV_PAL:")) {
    // Preview single color on all strips. Format: PRV_PAL:hex
    String hex = cmd.substring(8);
    parseHexColor(hex, &prv_r, &prv_g, &prv_b);
    setStrips(0xFF);
    isPreviewingPalette = true;
  }
  else if (cmd.startsWith("SET_PRF:")) {
    // Switch preview profile
    currentProfileIdx = cmd.substring(8).toInt() % NUM_PROFILES;
    isPreviewingPalette = false;
    logDebug("Preview PRF " + String(currentProfileIdx));
  }
  else if (cmd.startsWith("SET_DBG:")) {
    verboseDebug = (cmd.substring(8).toInt() == 1);
    String msg = verboseDebug ? "DBG:Verbose Debug Enabled" : "DBG:Verbose Debug Disabled";
    WebUSBSerial.println(msg);
    WebUSBSerial.flush();
    if (Serial) Serial.println(msg);
  }
  else if (cmd.startsWith("SAV_PAL:")) {
    // Format: SAV_PAL:idx:hex,name,isDef
    String payload = cmd.substring(8);
    int c1 = payload.indexOf(':');
    if (c1 > 0) {
      uint8_t i = payload.substring(0, c1).toInt();
      if (i < NUM_PALETTE) {
        String data = payload.substring(c1 + 1);
        int d1 = data.indexOf(',');
        int d2 = data.indexOf(',', d1 + 1);
        if (d1 > 0 && d2 > 0) {
          String hex = data.substring(0, d1);
          String name = data.substring(d1 + 1, d2);
          palette[i].isDefined = data.substring(d2 + 1).toInt();
          parseHexColor(hex, &palette[i].r, &palette[i].g, &palette[i].b);
          name.toCharArray(palette[i].name, NAME_LEN);
          logDebug("Rx Pal " + String(i));
        }
      }
    }
  }
  else if (cmd.startsWith("SAV_PRF:")) {
    // Format: SAV_PRF:pIdx:isDef:name:g1,g2..|c1,c2..
    String payload = cmd.substring(8);
    int c1 = payload.indexOf(':');
    int c2 = payload.indexOf(':', c1 + 1);
    int c3 = payload.indexOf(':', c2 + 1);
    int pipe = payload.indexOf('|');
    if (c1 > 0 && c2 > 0 && c3 > 0 && pipe > 0) {
      uint8_t pIdx = payload.substring(0, c1).toInt();
      if(pIdx >= NUM_PROFILES) return;
      
      profiles[pIdx].isDefined = payload.substring(c1 + 1, c2).toInt();
      String name = payload.substring(c2 + 1, c3);
      name.toCharArray(profiles[pIdx].name, PRF_NAME_LEN);
      
      String grpStr = payload.substring(c3 + 1, pipe);
      String colStr = payload.substring(pipe + 1);

      for (uint8_t i = 0; i < NUM_STRIPS; i++) {
        int gComma = grpStr.indexOf(',');
        profiles[pIdx].stripGroups[i] = (gComma > 0) ? grpStr.substring(0, gComma).toInt() : grpStr.toInt();
        if (gComma > 0) grpStr.remove(0, gComma + 1);

        int cComma = colStr.indexOf(',');
        profiles[pIdx].groupColors[i] = (cComma > 0) ? colStr.substring(0, cComma).toInt() : colStr.toInt();
        if (cComma > 0) colStr.remove(0, cComma + 1);
      }
      logDebug("Rx Prf " + String(pIdx));
    }
  }
  else if (cmd.startsWith("SAV_MSC:")) {
    String data = cmd.substring(8);
    int c1 = data.indexOf(',');
    int c2 = data.indexOf(',', c1 + 1);
    int c3 = data.indexOf(',', c2 + 1);
    int c4 = data.indexOf(',', c3 + 1);
    if (c1 > 0 && c2 > 0) {
      miscConfig.strobeFreq = data.substring(0, c1).toInt();
      miscConfig.strobeDuty = data.substring(c1 + 1, c2).toInt();
      if (c3 > 0) {
        miscConfig.defaultProfile = data.substring(c2 + 1, c3).toInt();
        miscConfig.defaultPalette = data.substring(c3 + 1, c4).toInt();
        miscConfig.useProfile = data.substring(c4 + 1).toInt();
      } else {
        miscConfig.defaultProfile = data.substring(c2 + 1).toInt();
      }
      logDebug("Rx Misc");
    }
  }
  else if (cmd.startsWith("PRV_STR:")) {
    isPreviewingStrobe = (cmd.substring(8).toInt() == 1);
  }
  else if (cmd == "COMMIT_EEPROM") {
    saveToEEPROM();
    WebUSBSerial.println("OK:SAVED");
    WebUSBSerial.flush();
    logDebug("EEPROM Written");
  }
}

bool modeToggled = false;
bool prevToggled = false;
bool nextToggled = false;
bool strobeAnimToggled = false;
unsigned long currentMillis = 0;

void handleInputs() {
  modeToggled = false;
  prevToggled = false;
  nextToggled = false;
  strobeAnimToggled = false;

  if (currentMillis - lastDebounceTime > 50) {
    uint8_t modeState = digitalRead(PIN_SW_MODE);
    uint8_t prevState = digitalRead(PIN_SW_PREV);
    uint8_t nextState = digitalRead(PIN_SW_NEXT);
    uint8_t strobeState = digitalRead(PIN_SW_STROBE);

    if (strobeState == LOW && lastStrobeState == HIGH) {
      if (!configMode && currentMode > 0) {
        miscConfig.lastAnimMode = currentMode;
        currentMode = 0;
        hardwareStrobeActive = true;
      } else {
        hardwareStrobeActive = !hardwareStrobeActive;
      }
      pendingStateSave = true;
      lastStateChangeTime = currentMillis;
    }
    if (modeState == LOW && lastModeState == HIGH) modeToggled = true;
    if (prevState == LOW && lastPrevState == HIGH) prevToggled = true;
    if (nextState == LOW && lastNextState == HIGH) nextToggled = true;
    
    lastStrobeState = strobeState;
    lastModeState = modeState;
    lastPrevState = prevState;
    lastNextState = nextState;
    lastDebounceTime = currentMillis;
  }
}

void processNormalModeInputs() {
  if (modeToggled) {
    if (currentMode == 0) {
      currentMode = miscConfig.lastAnimMode; 
      hardwareStrobeActive = false;
    }
    else {
      miscConfig.lastAnimMode = currentMode;
      currentMode = 0; 
    }
    currentSelectionState = SEL_NONE; // Exit selection
    pendingStateSave = true;
    lastStateChangeTime = currentMillis;
  }
  
  if (prevToggled || nextToggled) {
    pendingStateSave = true;
    lastStateChangeTime = currentMillis;
    
    if (currentMode > 0) {
      if (nextToggled) {
        currentMode = (currentMode < 5) ? currentMode + 1 : 1;
      } else if (prevToggled) {
        currentMode = (currentMode > 1) ? currentMode - 1 : 5;
      }
      miscConfig.lastAnimMode = currentMode;
    } else {
      if (currentSelectionState == SEL_NONE) {
        if (nextToggled) {
          currentSelectionState = SEL_PROFILE;
          useProfileCurrent = true;
        } else if (prevToggled) {
          currentSelectionState = SEL_PALETTE;
          useProfileCurrent = false;
        }
      } else if (currentSelectionState == SEL_PROFILE) {
        uint8_t nextIdx = currentProfileIdx;
        for (int i = 0; i <= NUM_PROFILES; i++) {
          if (prevToggled) {
            nextIdx = (nextIdx > 0) ? nextIdx - 1 : NUM_PROFILES;
          } else {
            nextIdx = (nextIdx + 1) % (NUM_PROFILES + 1);
          }
          if (nextIdx == NUM_PROFILES || profiles[nextIdx].isDefined) break;
        }
        currentProfileIdx = nextIdx;
        useProfileCurrent = true;
      } else if (currentSelectionState == SEL_PALETTE) {
        uint8_t nextIdx = currentPaletteIdx;
        for (int i = 0; i < NUM_PALETTE; i++) {
          if (prevToggled) {
            nextIdx = (nextIdx > 0) ? nextIdx - 1 : NUM_PALETTE - 1;
          } else {
            nextIdx = (nextIdx + 1) % NUM_PALETTE;
          }
          if (palette[nextIdx].isDefined) break;
        }
        currentPaletteIdx = nextIdx;
        useProfileCurrent = false;
      }
    }
  }

  if (pendingStateSave && (currentMillis - lastStateChangeTime >= SAVE_DELAY)) {
    currentSelectionState = SEL_NONE;
    pendingStateSave = false;
    bool changed = false;
    if (miscConfig.defaultProfile != currentProfileIdx) {
      miscConfig.defaultProfile = currentProfileIdx;
      changed = true;
    }
    if (miscConfig.defaultPalette != currentPaletteIdx) {
      miscConfig.defaultPalette = currentPaletteIdx;
      changed = true;
    }
    if (miscConfig.useProfile != (useProfileCurrent ? 1 : 0)) {
      miscConfig.useProfile = (useProfileCurrent ? 1 : 0);
      changed = true;
    }
    if (miscConfig.defaultMode != currentMode) {
      miscConfig.defaultMode = currentMode;
      changed = true;
    }
    if (miscConfig.defaultStrobe != (hardwareStrobeActive ? 1 : 0)) {
      miscConfig.defaultStrobe = (hardwareStrobeActive ? 1 : 0);
      changed = true;
    }
    
    if (changed) {
      EEPROM.put(EEPROM_ADDR_MISC, miscConfig);
      logDebug("Auto-saved all state");
    }
  }
}

void renderMode(bool strobeActive) {
  if (currentMode == 0) { // Solid
    runTDM(strobeActive, 0xFF, currentProfileIdx);
  }
  else if (currentMode == 1) { // Pendulum (Swing)
    static unsigned long lastPendulumUpdate = 0;
    static uint8_t pendulumStep = 0;
    // 22 steps. To match Wiper total cycle time (max 3200ms), 3200 / 22 ~= 145ms.
    int speedDelay = map(analogRead(PIN_POT_WIPER), 0, 1023, 145, 15); 
    
    if (currentMillis - lastPendulumUpdate >= speedDelay) {
      pendulumStep = (pendulumStep + 1) % 22;
      lastPendulumUpdate = currentMillis;
    }
    
    const uint8_t pendulumMasks[22] = {
      0x00, 0x01, 0x03, 0x07, 0x0E, 0x1C, 0x38, 0x70, 0xE0, 0xC0, 0x80,
      0x00, 0x80, 0xC0, 0xE0, 0x70, 0x38, 0x1C, 0x0E, 0x07, 0x03, 0x01
    };
    runTDM(strobeActive, pendulumMasks[pendulumStep], currentProfileIdx);
  }
  else if (currentMode == 2) { // Meteor / Chase (單向流星)
    static unsigned long lastMeteorUpdate = 0;
    static uint8_t meteorStep = 0;
    int speedDelay = map(analogRead(PIN_POT_WIPER), 0, 1023, 100, 10); 
    
    if (currentMillis - lastMeteorUpdate >= speedDelay) {
      meteorStep = (meteorStep + 1) % 12;
      lastMeteorUpdate = currentMillis;
    }
    
    const uint8_t meteorMasks[12] = {
      0x01, 0x03, 0x07, 0x0E, 0x1C, 0x38, 
      0x70, 0xE0, 0xC0, 0x80, 0x00, 0x00
    };
    runTDM(strobeActive, meteorMasks[meteorStep], currentProfileIdx);
  }
  else if (currentMode == 3) { // Wiper
    static unsigned long lastWiperUpdate = 0;
    static uint8_t wiperStep = 0;
    uint8_t wiperMask = 0xFF;
    int speedDelay = map(analogRead(PIN_POT_WIPER), 0, 1023, 200, 20); 
    
    if (currentMillis - lastWiperUpdate >= speedDelay) {
      wiperStep = (wiperStep + 1) % (NUM_STRIPS * 2);
      lastWiperUpdate = currentMillis;
    }

    if (wiperStep < NUM_STRIPS) wiperMask = (1 << (wiperStep + 1)) - 1;
    else wiperMask = ~((1 << ((wiperStep - NUM_STRIPS) + 1)) - 1);
    
    runTDM(strobeActive, wiperMask, currentProfileIdx);
  }
  else if (currentMode == 4) { // Tetris Stack (疊加積木)
    static unsigned long lastTetrisUpdate = 0;
    static int fillLevel = 7;
    static int fallingDot = 0;
    static int pauseCounter = 0;
    int speedDelay = map(analogRead(PIN_POT_WIPER), 0, 1023, 100, 15); 
    
    uint8_t tetrisMask = 0;
    if (pauseCounter > 0) {
      tetrisMask = 0xFF; // keep full during pause
    } else {
      for (int i = 7; i > fillLevel; i--) {
        tetrisMask |= (1 << i);
      }
      tetrisMask |= (1 << fallingDot);
    }

    if (currentMillis - lastTetrisUpdate >= speedDelay) {
      lastTetrisUpdate = currentMillis;
      if (pauseCounter > 0) {
        pauseCounter--;
        if (pauseCounter == 0) {
          fillLevel = 7;
          fallingDot = 0;
        }
      } else {
        fallingDot++;
        if (fallingDot >= fillLevel) {
          fillLevel--;
          fallingDot = 0;
          if (fillLevel < 0) {
            pauseCounter = 4; // pause for 4 steps when full
          }
        }
      }
    }
    runTDM(strobeActive, tetrisMask, currentProfileIdx);
  }
  else if (currentMode == 5) { // Peacock Expand (Center-Out)
    static unsigned long lastExpandUpdate = 0;
    static uint8_t expandStep = 0;
    int speedDelay = map(analogRead(PIN_POT_WIPER), 0, 1023, 320, 20); 
    
    if (currentMillis - lastExpandUpdate >= speedDelay) {
      expandStep = (expandStep + 1) % 6; // 0, 1, 2, 3, 4, 5
      lastExpandUpdate = currentMillis;
    }
    
    // (3,4) -> 0x18 (00011000)
    // (2,3,4,5) -> 0x3C (00111100)
    // (1,2,5,6) -> 0x66 (01100110)
    // (0,1,6,7) -> 0xC3 (11000011)
    // (0,7) -> 0x81 (10000001)
    // Pause -> 0x00 (00000000)
    const uint8_t expandMasks[6] = {0x18, 0x3C, 0x66, 0xC3, 0x81, 0x00};
    runTDM(strobeActive, expandMasks[expandStep], currentProfileIdx);
  }
}

void loop() {
  currentMillis = millis();

  handleInputs();

  bool strobeActive = true;
  if ((!configMode && hardwareStrobeActive && currentMode == 0) || (configMode && isPreviewingStrobe)) { 
    uint32_t periodMs = 1000 / (miscConfig.strobeFreq > 0 ? miscConfig.strobeFreq : 1);
    uint32_t onTimeMs = (periodMs * miscConfig.strobeDuty) / 100;
    if ((currentMillis % periodMs) >= onTimeMs) strobeActive = false;
  }

  if (configMode) {
    if (WebUSBSerial.available()) {
      String cmd = WebUSBSerial.readStringUntil('\n');
      processWebUSBCommand(cmd);
    }

    if (prevToggled || nextToggled) {
      void(* resetFunc) (void) = 0;
      resetFunc();
    }

    if (!isPreviewingPalette) {
      runTDM(strobeActive, 0xFF, currentProfileIdx); 
    } else {
      if (strobeActive) runSoftwarePWM(prv_r, prv_g, prv_b, 2550);
      else { setStrips(0); runSoftwarePWM(0, 0, 0, 2550); }
    }
  } 
  else {
    processNormalModeInputs();
    renderMode(strobeActive);
  }
}