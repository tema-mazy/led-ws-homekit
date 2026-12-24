#include "config.h"
#include "gradient_palettes.h"
#include <ArduinoOTA.h>
#include <EEPROM.h>
#include <FastLED.h>
#include <Ticker.h>
#include <WebServer.h>
#include <WiFiManager.h>
#include <html.h>
#include <esp_wifi.h>
#include <nvs_flash.h>

#ifdef HOMEKIT
#include <HomeSpan.h>
#include <qrcode.h>
#endif

#define TRIGGER_PIN 9 // BOOT button
#define RESET_PRESSES 10 // presses in a row that erase WiFi, HomeKit, settings
#define DENSITY 1

#define EEPROM_SIZE 128  // emulated in NVS, not shared with HomeKit
#define EEPROM_OFFSET 0
#define EEPROM_MARKER 27 // settings are initialized

FASTLED_USING_NAMESPACE

#if defined(FASTLED_VERSION) && (FASTLED_VERSION < 3001000)
#warning "Requires FastLED 3.1 or later; check github for latest code."
#endif

#ifdef LEDSTRIP
#define LED_TYPE WS2812B
#define COLOR_ORDER GRB
#define FRAMES_PER_SECOND 60

#else
#define LED_TYPE WS2811
#define COLOR_ORDER RGB
#define FRAMES_PER_SECOND 60
#endif
CRGB leds[NUM_LEDS + 1];

volatile unsigned int state = 1;
volatile unsigned int globalBrightness = 63;
volatile unsigned int globalDelay = 180;
volatile unsigned int brightnessBreath = 1;
volatile unsigned int cycleHue = 1;
volatile unsigned int hues = 5;
volatile unsigned int palc = 1;
volatile unsigned int pals = 20;
volatile unsigned int svv = 8; // snowfall speed, LEDs per second
volatile unsigned int tail = 2; // snowfall tail, LEDs

extern const TProgmemRGBGradientPalette_bytes
    gGradientPalettes[]; // These are for the fixed palettes in
                         // gradient_palettes.h
extern const uint8_t
    gGradientPaletteCount; // Total number of fixed palettes to display.
volatile uint8_t gCurrentPaletteNumber =
    0; // Current palette number from the 'playlist' of color palettes
volatile uint8_t cPattern = 0;
volatile uint8_t gHue = 0;
CRGB staticColor = CRGB::Red;
CRGBPalette16 gCurrentPalette;

WebServer server(80);

String ssid{"Mazy-IoT-Lights-"};

Ticker ttread;
Ticker blinker;

volatile bool lightRefresh = false; // loop() puts the status led back in order
unsigned long greenAt = 0;          // 0 = no green flash running
void flashGreen();

WiFiManager wifiManager;

#ifdef HOMEKIT
// HomeSpan runs in its own task. It only leaves requests here and loop() applies
// them, so only loop() ever touches the LEDs and settings.
volatile bool hkPending = false; // request waiting for loop()
volatile bool hkBusy = false;    // loop() is applying one
volatile bool hkOn = false;
volatile int hkBright = -1; // percent, -1 = not changed
volatile bool hkNewColor = false;
volatile float hkHue = 0; // degrees
volatile float hkSat = 0; // percent
CRGB hkColor;             // color HomeKit knows about

// globalBrightness (1..255) as HomeKit percent
int hkBrightness() {
  return constrain(((int)globalBrightness * 100 + 127) / 255, 1, 100);
}
#endif

/* effects */

bool initflag = true; // effect has just been selected

void rainbow() {
  // FastLED's built-in rainbow generator
  fill_rainbow(leds, NUM_LEDS, gHue, DENSITY);
}

void addGlitter(fract8 chanceOfGlitter) {
  if (random8() < chanceOfGlitter) {
    leds[random16(NUM_LEDS)] += CRGB::White;
  }
}

void glitter() {
  fadeToBlackBy(leds, NUM_LEDS, 25);
  addGlitter(80);
}

void confetti() {
  // random colored speckles that blink in and fade smoothly
  fadeToBlackBy(leds, NUM_LEDS, 16);
  int pos = random16(NUM_LEDS);
  leds[pos] += CHSV(gHue + random8(32), 200, globalBrightness);
  addGlitter(80);
}

uint32_t getPixColor(CRGB thisPixel) {
  return (((uint32_t)thisPixel.r << 16) | (thisPixel.g << 8) | thisPixel.b);
}

int prevPos = 0;
void sinelon() {
  // a colored dot sweeping back and forth, with fading trails
  fadeToBlackBy(leds, NUM_LEDS, 32);
  int pos = beatsin16(13, 0, NUM_LEDS - 1);
  if (pos >= prevPos) {
    for (int i = prevPos + 1; i <= pos; i++) {
      leds[i] += CHSV(gHue, 255, globalBrightness);
    }
  } else {
    for (int i = pos; i < prevPos; i++) {
      leds[i] += CHSV(gHue, 255, globalBrightness);
    }
  }
  prevPos = pos;
}

void drops() {
  // eight colored dots, weaving in and out of sync with each other
  fadeToBlackBy(leds, NUM_LEDS, 20);
  byte dothue = 0;
  for (int i = 0; i < 8; i++) {
    leds[beatsin16(i + 7, 0, NUM_LEDS - 1)] |=
        CHSV(dothue, 200, globalBrightness);
    dothue += 16;
  }
}

void bpm() {
  // colored stripes pulsing at a defined Beats-Per-Minute (BPM)
  uint8_t beat = beatsin8(32, 64, 255);
  for (int i = 0; i < NUM_LEDS; i++) {
    leds[i] =
        ColorFromPalette(gCurrentPalette, gHue + (i * 2), beat - (i * 10));
  }
}

void milis() {
  long ms = millis() / 500;
  leds[ms % NUM_LEDS] = (ms % 2 == 0) ? CRGB::Yellow : CRGB::Blue;
  leds[NUM_LEDS - ms % NUM_LEDS] = (ms % 2 == 0) ? CRGB::Blue : CRGB::Yellow;
  leds[(millis() / 50) % NUM_LEDS] =
      CHSV(gHue + random8(-10, 10), 200, globalBrightness);
  fadeToBlackBy(leds, NUM_LEDS, 10); // 8 bit, 1 = slow, 255 = fast
}

void colors() { fill_solid(leds, NUM_LEDS, CHSV(gHue, 255, globalBrightness)); }

void staticColorEffect() { fill_solid(leds, NUM_LEDS, staticColor); }

void fullBlack() {
  fill_solid(leds, NUM_LEDS, CRGB::Black);
  FastLED.show();
}

bool holdColor = false; // color picked in HomeKit: no automatic change
void plua() {

  if (initflag) {
    for (int c = 0; c < 4; c++) {
      for (int i = 0; i < NUM_LEDS / 4; i++) {
        switch (c) {
        case 0:
          leds[c * NUM_LEDS / 4 + i] = CRGB::Blue;
          break;
        case 1:
          leds[c * NUM_LEDS / 4 + i] = CRGB::Yellow;
          break;
        case 2:
          leds[c * NUM_LEDS / 4 + i] = CRGB::White;
          break;
        case 3:
          leds[c * NUM_LEDS / 4 + i] = CRGB::Red;
          break;
        }
      }
    }
    initflag = false;
  } else {
    EVERY_N_MILLISECONDS(50) {

      CRGB first = leds[0];
      for (int i = 1; i < NUM_LEDS; i++) {
        leds[i - 1] = leds[i];
      }
      leds[NUM_LEDS - 1] = first;
    }
  }
}

void initLeds(CRGB c) {
  for (int i = 0; i < 50; i++) {
    leds[i] = c;
    FastLED.delay(5);
    FastLED.show();
  }
  fill_solid(leds, NUM_LEDS, CRGB::Black);
}

#define COOLING 55
// SPARKING: What chance (out of 255) is there that a new spark will be lit?
// Higher chance = more roaring fire.  Lower chance = more flickery fire.
// Default 120, suggested range 50-200.
#define SPARKING 120

void Fire2012WithPalette() {
  // Array of temperature readings at each simulation cell
  fadeToBlackBy(leds, NUM_LEDS, 10); // 8 bit, 1 = slow, 255 = fast
  const int numLeds = (NUM_LEDS > 200) ? 200 : NUM_LEDS;

  static byte heat[200]; // Fixed size to avoid VLA

  // Step 1.  Cool down every cell a little
  for (int i = 0; i < numLeds; i++) {
    heat[i] = qsub8(heat[i], random8(0, ((COOLING * 10) / numLeds) + 2));
  }

  // Step 2.  Heat from each cell drifts 'up' and diffuses a little
  for (int k = numLeds - 1; k >= 2; k--) {
    heat[k] = (heat[k - 1] + heat[k - 2] + heat[k - 2]) / 3;
  }

  // Step 3.  Randomly ignite new 'sparks' of heat near the bottom
  if (random8() < SPARKING) {
    int y = random8(7);
    heat[y] = qadd8(heat[y], random8(160, 255));
  }

  // Step 4.  Map from heat cells to LED colors
  for (int j = 0; j < numLeds; j++) {
    // Scale the heat value from 0-255 down to 0-240
    // for best results with color palettes.
    byte colorindex = scale8(heat[j], 240);
    CRGB color =
        ColorFromPalette(gCurrentPalette, colorindex, globalBrightness);
    // CRGB color = ColorFromPalette( gCurrentPalette , colorindex);
    leds[j] = color;
  }
}

void candles() {
  for (int x = 0; x < NUM_LEDS; x++) {
    uint8_t flicker = random8(1, 80);
    leds[x] = CRGB(255 - flicker * 2, 150 - flicker, flicker / 2);
  }
} // candles()

void blendwave() {
  CRGB clr1;
  CRGB clr2;
  uint8_t speed;
  uint16_t loc1;

  speed = beatsin8(6, 0, 255);

  clr1 = blend(CHSV(beatsin8(3, 0, 255), 255, globalBrightness),
               CHSV(beatsin8(4, 0, 255), 255, globalBrightness), speed);
  clr2 = blend(CHSV(beatsin8(4, 0, 255), 255, globalBrightness),
               CHSV(beatsin8(3, 0, 255), 255, globalBrightness), speed);

  loc1 = beatsin16(10, 0, NUM_LEDS - 1);

  fill_gradient_RGB(leds, 0, clr2, loc1, clr1);
  fill_gradient_RGB(leds, loc1, clr2, NUM_LEDS - 1, clr1);

} // blendwave()

/* This is adapted from a routine created by Mark Kriegsman
 *  Usage - noise8();
 */

uint16_t dist = 12345; // A random number for our noise generator.
uint8_t scale = 30;    // Wouldn't recommend changing this on the fly, or the
                       // animation will be really blocky.

void noise8_pal() {

  for (int i = 0; i < NUM_LEDS; i++) { // Just ONE loop to fill up the LED array
                                       // as all of the pixels change.
    uint8_t index = inoise8(i * scale, dist + i * scale) %
                    255; // Get a value from the noise function. I'm using both
                         // x and y axis.
    leds[i] = ColorFromPalette(
        gCurrentPalette, index, globalBrightness,
        LINEARBLEND); // With that value, look up the 8 bit colour palette value
                      // and assign it to the current LED.
  }
  dist += beatsin8(10, 1, 4);
  // Moving along the distance (that random number we started out with). Vary it
  // a bit with a sine wave. In some sketches, I've used millis() instead of an
  // incremented counter. Works a treat.
} // noise8_pal()

uint8_t thisindex = 0;
void matrix_pal() {
  thisindex++;
  // One line matrix
  if (random8(90) > 80) {

    leds[NUM_LEDS - 1] = ColorFromPalette(gCurrentPalette, thisindex,
                                          globalBrightness, LINEARBLEND);
  } else {

    leds[NUM_LEDS - 1] = CHSV(gHue, 200, 50);
  }

  for (int i = 0; i < NUM_LEDS - 1; i++)
    leds[i] = leds[i + 1];

} // matrix_pal()

/*  This is from Serendipitous Circles from the August 1977 and April 1978
 * issues of Byte Magazine. I didn't do a very good job of it, but am at least
 * getting some animation and the routine is very short.
 */

/*  Usage - serendipitous_pal();
 */

uint16_t Xorig = 0x013;
uint16_t Yorig = 0x021;
uint16_t X = Xorig;
uint16_t Y = Yorig;
uint16_t Xn;
uint16_t Yn;

void serendipitous_pal() {

  EVERY_N_SECONDS(15) {
    X = Xorig;
    Y = Yorig;
  }

  // Xn = X - (Y / 2); Yn = Y + (Xn / 2);
  //   Xn = X-Y/2;   Yn = Y+Xn/2;
  //   Xn = X-(Y/2); Yn = Y+(X/2.1);
  //   Xn = X-(Y/3); Yn = Y+(X/1.5);
  Xn = X - (2 * Y);
  Yn = Y + (X / 2.1);

  X = Xn;
  Y = Yn;
  thisindex = (sin8(X) + cos8(Y)) / 2;
  leds[X % (NUM_LEDS)] = ColorFromPalette(gCurrentPalette, thisindex,
                                          globalBrightness, LINEARBLEND);
  fadeToBlackBy(leds, NUM_LEDS, 16); // 8 bit, 1 = slow, 255 = fast

} // serendipitous_pal()

// curtain: 6 strings of 50 LEDs, each hangs down, up, down, up
#define COLUMNS (NUM_LEDS * 4 / 50)

// drops with a tail fall from top to bottom in every column
void snow() {
  static int32_t pos[COLUMNS]; // from the top, 1/256 LED, negative = waiting
  static uint32_t last = 0;

  if (initflag) {
    initflag = false;
    fill_solid(leds, NUM_LEDS, CRGB::Black);
    for (int c = 0; c < COLUMNS; c++)
      pos[c] = -(int32_t)random16(50 * 256);
  }
  uint32_t now = millis();
  int dt = min(now - last, (uint32_t)50);
  last = now;
  int step = dt * 256 * (int)svv / 1000;

  // down to 5% after "tail" LEDs
  float fade = 256 * (1 - expf(-3.0f * step / 256 / (tail + 0.3f)));
  fadeToBlackBy(leds, NUM_LEDS, constrain((int)fade, 1, 255));
  for (int c = 0; c < COLUMNS; c++) {
    int start = c * NUM_LEDS / COLUMNS;
    int len = (c + 1) * NUM_LEDS / COLUMNS - start;
    pos[c] += step * (80 + c * 7 % 41) / 100; // columns differ in speed
    if (pos[c] < 0)
      continue;
    int y = pos[c] / 256;
    if (y >= len) {
      pos[c] = -(int32_t)random16(50 * 256);
      continue;
    }
    bool up = c % 2; // wired from the bottom to the top
    leds[up ? start + len - 1 - y : start + y] = CRGB::White;
    if (y + 1 < len) { // next LED lights up smoothly
      uint8_t part = pos[c] % 256;
      leds[up ? start + len - 2 - y : start + y + 1] |= CRGB(part, part, part);
    }
  }
}

byte meteorSize = 5;
byte meteorTrailDecay = 32;
int SpeedDelay = 30;
int mp = 0;

void meteorRain() {
  fadeToBlackBy(leds, NUM_LEDS, meteorTrailDecay);
  // draw meteor
  for (int j = 0; j < meteorSize; j++) {
    if ((mp - j < NUM_LEDS) && (mp - j >= 0)) {
      leds[mp - j] = CRGB::White;
    }
  }
  mp++;
  if (mp >= NUM_LEDS)
    mp = 0;
}

// slow pulse, a quarter up and down
void brightnessRoutine() {
  int range = globalBrightness / 4;
  FastLED.setBrightness(beatsin8(30, globalBrightness - range,
                                 min((int)globalBrightness + range, 255)));
}

// List of patterns to cycle through.  Each is defined as a separate function
// below.
typedef void (*SimplePatternList[])();
SimplePatternList gPatterns = {meteorRain,
                               confetti,
                               sinelon,
                               rainbow,
                               glitter,
                               drops,
                               bpm,
                               Fire2012WithPalette,
                               milis,
                               colors,
                               candles,
                               blendwave,
                               noise8_pal,
                               matrix_pal,
                               serendipitous_pal,
                               snow,
                               staticColorEffect};
int effectsEnabled[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                        1, 1, 1, 1, 1, 1, 1, 1, 1};
const char *effectsName[] = {
    "Метеор", "Конфеті", "Повзучка",    "Веселка", "Спалахи", "Крапельки",
    "Пульс",  "Вогонь",  "Секунди",     "Кольори", "Свічки",  "Хвилі",
    "Шум",    "Матриця", "Serendipity", "Снігопад",    "Колір"};

// SimplePatternList gPatterns = { rainbow };
#undef ARRAY_SIZE
#define ARRAY_SIZE(A) (sizeof(A) / sizeof((A)[0]))

bool checkOne() {
  uint sum = 0;
  for (unsigned int i = 0; i < ARRAY_SIZE(gPatterns); i++) {
    sum += effectsEnabled[i];
  }
  return (sum == 0);
}

void nextPattern() {
  initflag = true;
  holdColor = false;

  int cnt = 0;
  int next = (cPattern + 1) % ARRAY_SIZE(gPatterns);
  // add one to the current pattern number, and wrap around at the end
  while (effectsEnabled[next] != 1) {
    next = (next + 1) % ARRAY_SIZE(gPatterns);

    cnt++;
    if (cnt > 30) {
      Serial.println(F("All patterns OFF!!!: "));
      effectsEnabled[0] = 1;
      cPattern = 0;
      return;
    }
  }
  cPattern = next;
  Serial.print(F("New pattern: "));
  Serial.println(cPattern);
}

/* EEPROM */
void eeWriteInt(int pos, int val) {
  byte *p = (byte *)&val;
  EEPROM.write(pos, *p);
  EEPROM.write(pos + 1, *(p + 1));
  EEPROM.write(pos + 2, *(p + 2));
  EEPROM.write(pos + 3, *(p + 3));
}

int eeReadInt(int pos) {
  int val;
  byte *p = (byte *)&val;
  *p = EEPROM.read(pos);
  *(p + 1) = EEPROM.read(pos + 1);
  *(p + 2) = EEPROM.read(pos + 2);
  *(p + 3) = EEPROM.read(pos + 3);
  return val;
}

void storeSettings() {
  eeWriteInt(EEPROM_OFFSET + 0, state);
  eeWriteInt(EEPROM_OFFSET + 4, globalDelay);
  eeWriteInt(EEPROM_OFFSET + 8, globalBrightness);
  EEPROM.write(EEPROM_OFFSET + 12, brightnessBreath);
  EEPROM.write(EEPROM_OFFSET + 13, cycleHue);
  eeWriteInt(EEPROM_OFFSET + 14, hues);
  EEPROM.write(EEPROM_OFFSET + 19, palc);
  eeWriteInt(EEPROM_OFFSET + 20, pals);
  eeWriteInt(EEPROM_OFFSET + 24, svv);
  EEPROM.write(EEPROM_OFFSET + 28, tail + 1); // 0 = never saved
  EEPROM.write(EEPROM_OFFSET + 60, staticColor.r);
  EEPROM.write(EEPROM_OFFSET + 61, staticColor.g);
  EEPROM.write(EEPROM_OFFSET + 62, staticColor.b);

  for (int i = 0; i < ARRAY_SIZE(gPatterns); i++) {
    byte e = (effectsEnabled[i] == 1) ? 1 : 0;
    EEPROM.write(EEPROM_OFFSET + 30 + i, e);
    Serial.print(i);
    Serial.print(":");
    Serial.println(e);
  }
  EEPROM.write(EEPROM_OFFSET + 98, EEPROM_MARKER);
  EEPROM.commit();
}

void readSettings() {
  state = eeReadInt(EEPROM_OFFSET + 0);
  globalDelay = eeReadInt(EEPROM_OFFSET + 4);
  globalBrightness = eeReadInt(EEPROM_OFFSET + 8);
  brightnessBreath = EEPROM.read(EEPROM_OFFSET + 12);
  cycleHue = EEPROM.read(EEPROM_OFFSET + 13);
  hues = eeReadInt(EEPROM_OFFSET + 14);
  palc = EEPROM.read(EEPROM_OFFSET + 19);
  pals = eeReadInt(EEPROM_OFFSET + 20);
  svv = eeReadInt(EEPROM_OFFSET + 24);
  if (svv < 1 || svv > 30) // saved by an older version
    svv = 8;
  byte t = EEPROM.read(EEPROM_OFFSET + 28);
  tail = (t >= 1 && t <= 13) ? t - 1 : 2;
  staticColor.r = EEPROM.read(EEPROM_OFFSET + 60);
  staticColor.g = EEPROM.read(EEPROM_OFFSET + 61);
  staticColor.b = EEPROM.read(EEPROM_OFFSET + 62);

  for (int i = 0; i < ARRAY_SIZE(gPatterns); i++) {
    byte e = EEPROM.read(EEPROM_OFFSET + 30 + i);
    Serial.print(i);
    Serial.print(":");
    Serial.println(e);
    effectsEnabled[i] = (e == 1) ? 1 : 0;
  }
  if (checkOne())
    effectsEnabled[0] = 1;
  FastLED.setBrightness(globalBrightness);

}

/******************************/

const char _ETPL[] PROGMEM =
    "<li><label for='e%d'><input type='checkbox' value='1' id='e%d' name='e%d' "
    "%s><span>%s</span></label></li>";

/* webserver */
#ifdef HOMEKIT
extern volatile bool hkStarted;
bool hkPaired();
String pairingQr();
#endif

void handleRoot() {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/html; charset=utf-8", "");

  String head = FPSTR(_MIOT_HEAD);
  String body = FPSTR(_MIOT_BODY);
  String effname = (state == 1) ? effectsName[cPattern] : "OFF";
  body.replace("{mode}", effname);
  head.replace("{title}", String("X-Mas Lights: " + effname));
  body.replace("{millis}", String(millis()));
  body.replace("{state}",
               String((state == 0) ? "<b style='color:red;'>On</b>"
                                   : "<b style='color:blue;'>Off</b>"));
  body.replace("{statebage}", String((state == 1) ? "on" : "off"));
  body.replace("{newstate}", String((state == 1) ? "off" : "on"));

  server.sendContent(head);
  server.sendContent(body);

  server.sendContent_P(PSTR("<ul class=\"effects-list\">"));
  char c[255];
  for (int i = 0; i < (int)ARRAY_SIZE(gPatterns); i++) {
    snprintf_P(c, sizeof(c), _ETPL, i, i, i,
               (effectsEnabled[i] == 1) ? " checked " : "", effectsName[i]);
    server.sendContent(c);
  }
  server.sendContent_P(PSTR("</ul>"));

  String foot = FPSTR(_MIOT_FOOT);
  String qr;
#ifdef HOMEKIT
  if (hkStarted && !hkPaired())
    qr = pairingQr();
#endif
  foot.replace("{qr}", qr);
  foot.replace("{millis}", String(millis()));
  foot.replace("{brt}", String(globalBrightness));
  foot.replace("{brbr}", (brightnessBreath == 1) ? " checked " : "");
  foot.replace("{del}", String(globalDelay));
  foot.replace("{huec}", (cycleHue == 1) ? " checked " : "");
  foot.replace("{hues}", String(hues));
  foot.replace("{palc}", (palc == 1) ? " checked " : "");
  foot.replace("{pals}", String(pals));
  foot.replace("{fps}", String(FRAMES_PER_SECOND));
  foot.replace("{svv}", String(svv));
  foot.replace("{tail}", String(tail));
  char hexColor[8];
  snprintf(hexColor, sizeof(hexColor), "#%02X%02X%02X", staticColor.r,
           staticColor.g, staticColor.b);
  foot.replace("{stclr}", String(hexColor));
  foot.replace("{signal}", String(WiFi.RSSI()));

  server.sendContent(foot);
  server.sendContent(""); // Finalize chunked response
}

void updateVars() {
  String message = "";
  message += "\nArguments: ";
  message += server.args();
  message += "\n";

  for (uint8_t i = 0; i < server.args(); i++) {
    message += " " + server.argName(i) + ": " + server.arg(i) + "\n";
  }

  Serial.println(message);

  globalBrightness = server.arg("brt").toInt();
  FastLED.setBrightness(globalBrightness);
  globalDelay = server.arg("del").toInt();

  brightnessBreath = server.arg("brbr").toInt();

  cycleHue = server.arg("huec").toInt();
  hues = server.arg("hues").toInt();

  palc = server.arg("palc").toInt();
  pals = server.arg("pals").toInt();

  svv = constrain(server.arg("svv").toInt(), 1, 30);
  if (server.hasArg("tail"))
    tail = constrain(server.arg("tail").toInt(), 0, 12);

  if (server.hasArg("stclr")) {
    String hex = server.arg("stclr");
    if (hex.startsWith("#"))
      hex = hex.substring(1);
    long number = strtol(hex.c_str(), NULL, 16);
    staticColor.r = number >> 16;
    staticColor.g = (number >> 8) & 0xFF;
    staticColor.b = number & 0xFF;
  }

  for (int i = 0; i < ARRAY_SIZE(gPatterns); i++) {
    effectsEnabled[i] = (server.arg("e" + String(i)).toInt() == 1) ? 1 : 0;
  }

  if (checkOne())
    effectsEnabled[0] = 1;
}

void handleNext() {
  flashGreen();
  nextPattern();
  server.sendHeader("Location", String("/"), true);
  server.send(302, "text/plain", "/");
  server.client().stop(); // Stop is needed because we sent no content length
}

void changeState(int s) {
  state = s;
  if (state == 1) {
    Serial.println(F("STATE: 1"));
  } else {
    fullBlack();
    Serial.println(F("STATE: 0"));
  }
  storeSettings();
}
void handleState() {
  flashGreen();
  state = (server.arg("s") == "on");
  changeState(state);
  server.sendHeader("Location", String("/"), true);
  server.send(302, "text/plain", "/");
  server.client().stop(); // Stop is needed because we sent no content length
}
void handleSave() {
  flashGreen();
  // update vars
  updateVars();
  // save to memory
  storeSettings();
  cPattern = ARRAY_SIZE(gPatterns) - 1;
  nextPattern();
  FastLED.setBrightness(globalBrightness);

  server.sendHeader("Location", String("/"), true);
  server.send(302, "text/plain", "/");
  // Empty content inhibits Content-length header so we have to close the socket
  // ourselves.
  server.client().stop(); // Stop is needed because we sent no content length
}

void resetSettings() {
  Serial.println(F("Reset settings, reboot..."));
  delay(300);
  nvs_flash_erase(); // WiFi, HomeKit pairing and settings all live in NVS
  ESP.restart();
}

void handleReset() {
  server.sendHeader("Location", String("/"), true);
  server.send(302, "text/plain", "/");
  server.client().stop(); // Stop is needed because we sent no content length
  resetSettings();
}

volatile unsigned long buttlastSent = 0;
volatile bool resetRequested = false;
volatile bool setNext = false;
volatile bool setState = false;
volatile int pressCnt = 0;

#ifdef HOMEKIT
volatile bool hkAction = false;
volatile bool hkStarted = false;

bool hkPaired() {
  return homeSpan.controllerListBegin() != homeSpan.controllerListEnd();
}

// pairing code as an inline SVG, for the web page
String pairingQr() {
  static String svg; // the display callback has no user data
  HapQR payload;
  esp_qrcode_config_t cfg = {};
  cfg.max_qrcode_version = 4;
  cfg.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
  cfg.display_func = [](esp_qrcode_handle_t qr) {
    int n = esp_qrcode_get_size(qr);
    svg = "<div style='text-align:center;margin-bottom:20px'><svg "
                 "width='200' height='200' shape-rendering='crispEdges' "
                 "viewBox='-4 -4 " + String(n + 8) + " " + String(n + 8) +
                 "'><path fill='#fff' d='M-4-4h99v99h-99z'/><path d='";
    for (int y = 0; y < n; y++)
      for (int x = 0; x < n; x++)
        if (esp_qrcode_get_module(qr, x, y))
          svg += "M" + String(x) + " " + String(y) + "h1v1h-1z";
    svg += "'/></svg><br>Apple Home: <b>";
    svg += String(DEFAULT_SETUP_CODE).substring(0, 4) + "-" +
           String(DEFAULT_SETUP_CODE).substring(4) + "</b></div>";
  };
  esp_qrcode_generate(&cfg, payload.get(atoi(DEFAULT_SETUP_CODE), DEFAULT_QR_ID,
                                        (uint8_t)Category::Lighting));
  return svg;
}

// hue in degrees, saturation in percent
void colorToHk(CRGB c, float &hue, float &sat) {
  int hi = max(c.r, max(c.g, c.b));
  int d = hi - min(c.r, min(c.g, c.b));
  hue = 0;
  sat = hi ? 100.0f * d / hi : 0;
  if (d == 0)
    return;
  if (hi == c.r)
    hue = 60.0f * (c.g - c.b) / d;
  else if (hi == c.g)
    hue = 60.0f * (c.b - c.r) / d + 120;
  else
    hue = 60.0f * (c.r - c.g) / d + 240;
  if (hue < 0)
    hue += 360;
}

struct HkLight : Service::LightBulb {
  SpanCharacteristic *on = new Characteristic::On(state == 1);
  SpanCharacteristic *bright = new Characteristic::Brightness(hkBrightness());
  SpanCharacteristic *hue, *sat;

  HkLight() {
    float h, s;
    hkColor = staticColor;
    colorToHk(hkColor, h, s);
    hue = new Characteristic::Hue(h);
    sat = new Characteristic::Saturation(s);
  }
  void reportColor() {
    float h, s;
    colorToHk(hkColor, h, s);
    hue->setVal(h);
    sat->setVal(s);
  }

  boolean update() override {
    hkOn = on->getNewVal();
    hkBright = bright->updated() ? bright->getNewVal() : -1;
    if (hue->updated() || sat->updated()) {
      hkHue = hue->getNewVal<float>();
      hkSat = sat->getNewVal<float>();
      hkNewColor = true;
    }
    hkPending = true;
    hkAction = true;
    return true;
  }
  // report changes made by the web page or the button
  void loop() override {
    if (hkPending || hkBusy)
      return;
    if (on->getVal() != (int)(state == 1))
      on->setVal(state == 1);
    if (bright->getVal() != hkBrightness())
      bright->setVal(hkBrightness());
    if (hkColor != staticColor) {
      hkColor = staticColor;
      reportColor();
    }
  }
};

struct HkNextEffect : Service::Switch {
  SpanCharacteristic *on = new Characteristic::On(false);

  boolean update() override {
    if (on->getNewVal()) {
      setNext = true;
      hkAction = true;
    }
    return true;
  }
  // momentary switch: flip back off
  void loop() override {
    if (on->getVal() && on->timeVal() > 500)
      on->setVal(false);
  }
};

void homekitSetup(const String &wifiSsid, const String &wifiPass) {
  WiFi.setAutoReconnect(false);
  homeSpan.setPortNum(1201); // 80 is the web page
  homeSpan.setLogLevel(0);
  homeSpan.setSerialInputDisable(true);
  homeSpan.setWifiCredentials(wifiSsid.c_str(), wifiPass.c_str());
  homeSpan.begin(Category::Lighting, "Mazy's Magic Leds", "mazy-leds",
                 "ESP32/WS28xx");
  new SpanAccessory();
  new Service::AccessoryInformation();
  new Characteristic::Identify();
  new Characteristic::Manufacturer("Mazy Wunderwaffel Technology");
  new Characteristic::Model("ESP32/WS28xx");
  new Characteristic::FirmwareRevision("4.0");
  new HkLight();
  new HkNextEffect();
  homeSpan.setPairCallback([](boolean) { lightRefresh = true; });
  homeSpan.autoPoll(8192, 1, 0);
  hkStarted = true;
  lightRefresh = true;
}

void handleHomekit() {
  if (!hkPending)
    return;
  hkBusy = true;
  hkPending = false; // clear first, so a newer request is not lost
  int bright = hkBright;
  if (bright > 0) {
    globalBrightness = max(1, bright * 255 / 100);
    FastLED.setBrightness(globalBrightness);
  }
  if (hkNewColor) {
    hkNewColor = false;
    float r, g, b;
    LedPin::HSVtoRGB(hkHue, hkSat / 100, 1, &r, &g, &b);
    staticColor = CRGB(lroundf(r * 255), lroundf(g * 255), lroundf(b * 255));
    hkColor = staticColor;
    cPattern = ARRAY_SIZE(gPatterns) - 1; // static color effect
    holdColor = true;
  }
  changeState(hkOn && bright != 0 ? 1 : 0);
  hkBusy = false;
}
#endif

void handleButtonActions() {
  if (setState) {
    setState = false;
    changeState(1 - state);
  }
  if (setNext) {
    setNext = false;
    nextPattern();
  }
}

// own task: the reset must work while setup() is blocked by the WiFi portal
void resetTask(void *) {
  while (!resetRequested)
    delay(50);
  resetSettings();
}

volatile unsigned long buttDownAt = 0;

void IRAM_ATTR button_ISR() {
  unsigned long now = millis();
  if (digitalRead(TRIGGER_PIN) == LOW) {
    buttDownAt = now;
    return;
  }
  if (buttDownAt == 0 || now - buttDownAt < 30) // jitter
    return;
  buttDownAt = 0;

  if (now - buttlastSent > 2000)
    pressCnt = 0;
  buttlastSent = now;
  pressCnt++;
  if (pressCnt == 1)
    setNext = true;
  if (pressCnt == 3)
    setState = true;
  if (pressCnt >= RESET_PRESSES) {
    pressCnt = 0;
    resetRequested = true;
  }
}

// onboard RGB led
// red: own AP, blue blink: no WiFi, orange blink: HomeKit not paired,
// green flash: web or HomeKit action
bool statusLedOn = false;
volatile bool blinkOrange = false;
void statusLed(bool on) {
  statusLedOn = on;
  if (blinkOrange)
    rgbLedWrite(RGB_BUILTIN, on ? 20 : 0, on ? 7 : 0, 0);
  else
    rgbLedWrite(RGB_BUILTIN, 0, 0, on ? 20 : 0);
}

void blink() { statusLed(!statusLedOn); }

void blinkBlue(float seconds) {
  blinkOrange = false;
  blinker.attach(seconds, blink);
}

// steady red: the board runs its own AP (setup portal or fallback)
void apLight() {
  blinker.detach();
  rgbLedWrite(RGB_BUILTIN, 20, 0, 0);
}

void ledOff() {
  blinker.detach();
  statusLed(false);
}

void flashGreen() {
  blinker.detach();
  rgbLedWrite(RGB_BUILTIN, 0, 20, 0);
  greenAt = millis() | 1;
}

// show what the board is doing now, runs in loop()
void showStatus() {
  if (WiFi.getMode() & WIFI_AP) {
    apLight();
    return;
  }
  ledOff();
  if (!WiFi.isConnected()) {
    blinkBlue(1.0);
    return;
  }
#ifdef HOMEKIT
  if (hkStarted && !hkPaired()) {
    blinkOrange = true;
    blinker.attach(1.0, blink);
  }
#endif
}

void handleStatusLight() {
#ifdef HOMEKIT
  if (hkAction) {
    hkAction = false;
    flashGreen();
  }
#endif
  if (greenAt && millis() - greenAt < 200)
    return;
  if (greenAt || lightRefresh) {
    greenAt = 0;
    lightRefresh = false;
    showStatus();
  }
}

void onWifiConnect(WiFiEvent_t event, WiFiEventInfo_t info) {
  Serial.print(F("# Connected! IP address: "));
  Serial.println(WiFi.localIP());
  WiFi.setTxPower(WIFI_POWER_8_5dBm); // full power stalls this board's radio
  ledOff();
  lightRefresh = true;
}

// spots a mistyped password (layout, stray spaces) without printing it
void logPasswordShape() {
  wifi_config_t c;
  if (esp_wifi_get_config(WIFI_IF_STA, &c) != ESP_OK)
    return;
  int len = strnlen((const char *)c.sta.password, sizeof(c.sta.password));
  int odd = 0;
  for (int i = 0; i < len; i++)
    if (c.sta.password[i] < 33 || c.sta.password[i] > 126)
      odd++;
  Serial.printf("# Saved password: %d bytes, %d spaces or non-ASCII\n", len, odd);
}

void onWifiDisconnect(WiFiEvent_t event, WiFiEventInfo_t info) {
  Serial.printf("# Disconnected from Wi-Fi: %s\n",
                WiFi.disconnectReasonName(
                    (wifi_err_reason_t)info.wifi_sta_disconnected.reason));
  // the WiFi core (and HomeSpan, if enabled) does the retrying
  if (info.wifi_sta_disconnected.reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT)
    logPasswordShape();
  if (WiFi.getMode() & WIFI_AP)
    apLight();
  else
    blinkBlue(1.0);
}

// gets called when WiFiManager enters configuration mode
void configModeCallback(WiFiManager *myWiFiManager) {
  Serial.print(F("@@ Entered config mode IP:"));
  Serial.println(WiFi.softAPIP());
  apLight();
}

void _iototasetup() {
  ArduinoOTA.setPassword(OTAKEY);
  ArduinoOTA.setTimeout(5000); // default 1 s is too short on weak WiFi
  ArduinoOTA.onStart([]() {
    fullBlack();
    blinkBlue(0.3);
  });
  ArduinoOTA.onEnd([]() {
    statusLed(false);
    for (int i = 0; i < 20; i++) {
      statusLed(true);
      delay(i * 2);
      statusLed(false);
      delay(i * 2);
    }
    statusLed(true);
    ESP.restart();
  });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    statusLed((progress / 8192) % 2);
  });
  ArduinoOTA.onError([](ota_error_t error) {
    lightRefresh = true;
    Serial.printf("Error[%u]: ", error);
    if (error == OTA_AUTH_ERROR)
      Serial.println("Auth Failed");
    else if (error == OTA_BEGIN_ERROR)
      Serial.println("Begin Failed");
    else if (error == OTA_CONNECT_ERROR)
      Serial.println("Connect Failed");
    else if (error == OTA_RECEIVE_ERROR)
      Serial.println("Receive Failed");
    else if (error == OTA_END_ERROR)
      Serial.println("End Failed");
  });
#ifdef HOMEKIT
  ArduinoOTA.setMdnsEnabled(false); // HomeSpan owns mDNS, upload by IP
#endif
  ArduinoOTA.begin();
}

boolean isIp(String str) {
  for (size_t i = 0; i < str.length(); i++) {
    int c = str.charAt(i);
    if (c != '.' && (c < '0' || c > '9')) {
      return false;
    }
  }
  return true;
}
String toStringIp(IPAddress ip) {
  String res = "";
  for (int i = 0; i < 3; i++) {
    res += String((ip >> (8 * i)) & 0xFF) + ".";
  }
  res += String(((ip >> 8 * 3)) & 0xFF);
  return res;
}

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0); // never wait for a USB reader
  Serial.println(F("# Mazy IoT WunderWaffel boot"));
  ssid = ssid + String((uint32_t)(ESP.getEfuseMac() >> 24), 16);

  pinMode(TRIGGER_PIN, INPUT_PULLUP);

  Serial.println(F("# Button attach "));
  attachInterrupt(digitalPinToInterrupt(TRIGGER_PIN), button_ISR, CHANGE);
  xTaskCreate(resetTask, "reset", 4096, NULL, 2, NULL);

  Serial.println(F("# EEPROM "));
  // EEPROM
  EEPROM.begin(EEPROM_SIZE);
  delay(250);
  if (EEPROM.read(EEPROM_OFFSET + 98) != EEPROM_MARKER) { // first run
    Serial.println(F("# first run detected "));
    storeSettings();
  } else {
    readSettings();
    nextPattern();
  }

  Serial.println(F("# Init LED "));
  pinMode(LED_DATA_PIN, OUTPUT);
  FastLED.addLeds<LED_TYPE, LED_DATA_PIN, COLOR_ORDER>(leds, NUM_LEDS)
      .setCorrection(TypicalLEDStrip);
  FastLED.setMaxPowerInVoltsAndMilliamps(5, MAX_MILLIAMPS);

  // set master brightness control
  FastLED.setBrightness(globalBrightness);

  Serial.println(F(" done."));
  initLeds(CRGB::Red);

#ifdef HOMEKIT
  // HomeSpan starts WiFi before setup() with saving to flash disabled: restart
  // it, or the network entered in the portal is forgotten on reboot
  WiFi.mode(WIFI_OFF);
  WiFi.persistent(true);
#endif

  wifiManager.setDebugOutput(false);
  wifiManager.setAPCallback(configModeCallback);
  // portal form submitted: blink blue while trying, red again if it fails
  wifiManager.setPreSaveConfigCallback([]() { blinkBlue(0.3); });
  wifiManager.setConnectTimeout(20); // saved network, then the portal opens
  wifiManager.setConfigPortalTimeout(60);

  Serial.println(F("# WiFi manager start..."));

  blinkBlue(0.6);

  WiFi.onEvent(onWifiConnect, ARDUINO_EVENT_WIFI_STA_GOT_IP);
  WiFi.onEvent(onWifiDisconnect, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.setAutoReconnect(true); // HomeSpan turned it off, it retries by itself later
  WiFi.setSleep(false); // power saving makes the web page and OTA slow
  bool wifiOk = wifiManager.autoConnect(ssid.c_str());
  String wifiSsid = wifiManager.getWiFiSSID();
  bool hasSavedWifi = wifiSsid.length() > 0;

  if (WiFi.isConnected()) {
    Serial.print(F("# Connected! IP address: "));
    Serial.println(WiFi.localIP());
    ledOff();
  }

  initLeds(CRGB::Blue);

  Serial.println(F("# OTA setup "));
  _iototasetup();

  Serial.print(F("# HTTP server .."));
  // web server
  server.on("/", handleRoot);
  server.on("/save", handleSave);
  server.on("/next", handleNext);
  server.on("/state", handleState);
  server.on("/reset", handleReset);
  server.onNotFound([]() {
    if (!isIp(server.hostHeader())) {
      Serial.println(F("Request redirected to captive portal"));
      server.sendHeader(
          F("Location"),
          String("http://") + toStringIp(server.client().localIP()), true);
      server.send(302, "text/plain",
                  ""); // Empty content inhibits Content-length header so we
                       // have to close the socket ourselves.
      server.client()
          .stop(); // Stop is needed because we sent no content length
      return;
    }

    server.send(404, "text/plain", "nothing here");
  });
  server.begin();
  random16_add_entropy(random8());
  Serial.println(F(" started"));

  gCurrentPaletteNumber = random8(0, gGradientPaletteCount);
  gCurrentPalette = gGradientPalettes[gCurrentPaletteNumber];
#ifdef HOMEKIT
  if (hasSavedWifi) {
    Serial.println(F(" Homekit setup"));
    homekitSetup(wifiSsid, wifiManager.getWiFiPass());
  }
#endif
  if (!wifiOk) {
    Serial.println(F("# WiFi AP start..."));
    // keep retrying the saved network (if any) while the AP is up
    WiFi.mode(hasSavedWifi ? WIFI_AP_STA : WIFI_AP);
    WiFi.softAPConfig(IPAddress(10, 0, 0, 10), IPAddress(10, 0, 0, 10),
                      IPAddress(255, 255, 255, 0)); // subnet FF
    WiFi.softAP(ssid.c_str());
    Serial.print("AP IP address: ");
    Serial.println(WiFi.softAPIP());
    apLight();
    if (hasSavedWifi)
      WiFi.begin();
  }
  initLeds(CRGB::Green);
  fullBlack(); // loop() sends nothing while off

  Serial.println(F(" done "));
}

void loop() {
  ArduinoOTA.handle();
#ifdef HOMEKIT
  handleHomekit();
#endif
  server.handleClient();

  // router is back: drop the fallback AP
  if (WiFi.getMode() == WIFI_AP_STA && WiFi.isConnected()) {
    WiFi.mode(WIFI_STA);
    lightRefresh = true;
  }

  handleButtonActions();
  handleStatusLight();

  if (state == 1) {
    EVERY_N_MILLISECONDS(1000 / FRAMES_PER_SECOND) {

      gPatterns[cPattern]();

      if (cycleHue == 1 &&
          !(cPattern == 0 || cPattern == 7 || cPattern == 11)) { // fire & waves
        EVERY_N_MILLISECONDS_I(timingObj, 20) {
          timingObj.setPeriod(hues);
          gHue++;
        }
      }
      if (palc == 1) {
        EVERY_N_SECONDS_I(timingObj, 5) {
          timingObj.setPeriod(pals);
          gCurrentPaletteNumber++;
          if (gCurrentPaletteNumber >= gGradientPaletteCount)
            gCurrentPaletteNumber = 0;
          gCurrentPalette = gGradientPalettes[gCurrentPaletteNumber];
        }
      } else {
        if (cPattern == 7)
          gCurrentPalette = fire_gp; // fire_gp
        if (cPattern == 13)
          gCurrentPalette = es_emerald_dragon_08_gp; // MATRIX
      }

      // not for meteor, rainbow and snowfall
      if (brightnessBreath == 1 &&
          !(cPattern == 0 || cPattern == 3 || cPattern == 15))
        brightnessRoutine();
      else
        FastLED.setBrightness(globalBrightness);

      EVERY_N_SECONDS_I(timingObj, 5) {
        timingObj.setPeriod(globalDelay);
        if (!holdColor)
          nextPattern();
      } // change patterns periodically
      FastLED.show();
    }
  }
}
