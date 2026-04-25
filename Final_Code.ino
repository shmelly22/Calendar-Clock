#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecureBearSSL.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <time.h>

// Display settings for the OLED FeatherWing
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 32
#define OLED_ADDR 0x3C

// Output pins for the physical alarm parts
#define BUZZER_PIN 2
#define HAPTIC1_PIN 14
#define HAPTIC2_PIN 12

// RGB pins
#define LED_R_PIN 13
#define LED_G_PIN 15
#define LED_B_PIN 16

#define RGB_COMMON_ANODE false

// WiFi info
const char* ssid = "Wifi Name";
const char* password = "Wifi Password";

// Internet time
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = -7 * 3600;
const int daylightOffset_sec = 3600;

// Google Apps Script endpoint
const char* scriptUrl = "https://script.google.com/macros/s/AKfycbxUfeyL1RGN6S4NvwJIL7ZxCVu3sBkKlO7Fpk1h4XEMxc6K46MEa2fWQ2FNECHNmCuJmA/exec";

// OLED display object
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

// Calendar info from Google
bool hasEvent = false;
String eventTitle = "No event";
int startMinutesFromMidnight = -1;

// Timers for things that happen repeatedly
unsigned long lastFetch = 0;          // last time calendar was updated
unsigned long lastScreenSwitch = 0;   // last time OLED switched views
unsigned long alarmStartMs = 0;       // when alarm started

// Program state
bool showTimeScreen = true;
bool alarmActive = false;

// So the alarm only triggers once for the same event
int lastAlarmDay = -1;
int lastAlarmStartMinute = -1;

// Shortens long event names for small OLED
String shortenText(String s, int maxLen) {
  if ((int)s.length() <= maxLen) return s;
  return s.substring(0, maxLen - 3) + "...";
}

// Version of getting local time
// The ESP sometimes think it has a time before NTP actually sync
bool getLocalTimeSafe(struct tm* timeinfo) {
  time_t now = time(nullptr);

  // Small time values usually mean it is still near 1970 so the clock has not synced yet
  if (now < 100000) return false;

  localtime_r(&now, timeinfo);
  return true;
}

// How many minutes are left until the next event
// -1000 = no valid event
// -1001 = time has not synced yet
int minutesToEventNow() {
  if (!hasEvent || startMinutesFromMidnight < 0) return -1000;

  struct tm timeinfo;
  if (!getLocalTimeSafe(&timeinfo)) return -1001;

  int currentMinutes = timeinfo.tm_hour * 60 + timeinfo.tm_min;
  int diff = startMinutesFromMidnight - currentMinutes;

  // Handles an event that is tomorrow but just after midnight
  if (diff < -720) diff += 1440;

  return diff;
}

// Sets the RGB LED color
void setRgbColor(uint8_t r, uint8_t g, uint8_t b) {
#if RGB_COMMON_ANODE
  analogWrite(LED_R_PIN, 255 - r);
  analogWrite(LED_G_PIN, 255 - g);
  analogWrite(LED_B_PIN, 255 - b);
#else
  analogWrite(LED_R_PIN, r);
  analogWrite(LED_G_PIN, g);
  analogWrite(LED_B_PIN, b);
#endif
}

// Updates the RGB LED based on how close event is
// During the last 10 minutes red and green fade down while blue fades up
void updateEventLed() {
  int mins = minutesToEventNow();

  // Nothing to show yet
  if (mins == -1000 || mins == -1001) {
    setRgbColor(0, 0, 0);
    return;
  }

  // While the alarm is running blink blue
  if (alarmActive) {
    bool blinkOn = ((millis() / 250) % 2 == 0);
    setRgbColor(0, 0, blinkOn ? 255 : 0);
    return;
  }

  // Once the event started stay blue
  if (mins <= 0) {
    setRgbColor(0, 0, 255);
    return;
  }

  // More than 10 minutes away stay yellow
  if (mins > 10) {
    setRgbColor(255, 255, 0);
    return;
  }

  // 10 min away =yellow
  // 0 min away  =blue
  int yellowAmount = map(mins, 0, 10, 0, 255);
  int blueAmount = map(10 - mins, 0, 10, 0, 255);

  setRgbColor(yellowAmount, yellowAmount, blueAmount);
}

// Connects board to WiFi
void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);

  int tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries < 60) {
    delay(500);
    tries++;
  }
}

// Syncs the ESP8266 clock with the internet
void syncTime() {
  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);

  struct tm timeinfo;
  int tries = 0;

  while (!getLocalTimeSafe(&timeinfo) && tries < 30) {
    delay(500);
    tries++;
  }
}

// Calls the Google Apps Script and updates the next event info
void fetchCalendarData() {
  if (WiFi.status() != WL_CONNECTED) return;

  std::unique_ptr<BearSSL::WiFiClientSecure> client(new BearSSL::WiFiClientSecure);
  client->setInsecure();

  HTTPClient https;
  https.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

  if (!https.begin(*client, scriptUrl)) return;

  int httpCode = https.GET();

  if (httpCode > 0) {
    String payload = https.getString();

    StaticJsonDocument<768> doc;
    DeserializationError err = deserializeJson(doc, payload);

    if (!err) {
      hasEvent = doc["hasEvent"] | false;
      eventTitle = doc["title"] | "No event";
      startMinutesFromMidnight = doc["startMinutesFromMidnight"] | -1;
    }
  }

  https.end();
}

// Shows the current time on the OLED
void drawTimeScreen() {
  struct tm timeinfo;

  if (!getLocalTimeSafe(&timeinfo)) {
    display.clearDisplay();
    display.setTextColor(WHITE);
    display.setTextSize(1);
    display.setCursor(0, 10);
    display.println("Time not synced");
    display.display();
    return;
  }

  display.clearDisplay();
  display.setTextColor(WHITE);
  display.setTextSize(2);
  display.setCursor(10, 8);
  display.printf("%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
  display.display();
}

// Shows the next event and countdown on the screen
void drawEventScreen() {
  display.clearDisplay();
  display.setTextColor(WHITE);
  display.setTextSize(1);

  if (hasEvent) {
    int mins = minutesToEventNow();

    display.setCursor(0, 0);
    display.println("Next Event");

    display.setCursor(0, 12);
    display.println(shortenText(eventTitle, 20));

    display.setCursor(0, 24);

    if (mins >= 0) {
      if (mins < 60) {
        display.print("In ");
        display.print(mins);
        display.print(" min");
      } else {
        int hrs = mins / 60;
        int rem = mins % 60;

        display.print("In ");
        display.print(hrs);
        display.print("h ");
        display.print(rem);
        display.print("m");
      }
    } else if (mins > -1000) {
      int passed = -mins;

      if (passed < 60) {
        display.print("Started ");
        display.print(passed);
        display.print(" min ago");
      } else {
        int hrs = passed / 60;
        int rem = passed % 60;

        display.print("Started ");
        display.print(hrs);
        display.print("h ");
        display.print(rem);
        display.print("m");
      }
    } else if (mins == -1001) {
      display.print("Time sync error");
    } else {
      display.print("No start time");
    }
  } else {
    display.setCursor(0, 10);
    display.println("No upcoming");
    display.setCursor(0, 20);
    display.println("event");
  }

  display.display();
}

// Starts the physical alarm
void startAlarm() {
  alarmActive = true;
  alarmStartMs = millis();

  digitalWrite(BUZZER_PIN, HIGH);
  digitalWrite(HAPTIC1_PIN, HIGH);
  digitalWrite(HAPTIC2_PIN, HIGH);
}

// Turns the alarm off after 3 seconds
void updateAlarm() {
  if (!alarmActive) return;

  if (millis() - alarmStartMs >= 3000UL) {
    alarmActive = false;

    digitalWrite(BUZZER_PIN, LOW);
    digitalWrite(HAPTIC1_PIN, LOW);
    digitalWrite(HAPTIC2_PIN, LOW);
  }
}

// Checks if the event is 10 minutes away
// If yes it trigger alarm once
void checkAlarmTrigger() {
  if (!hasEvent || startMinutesFromMidnight < 0 || alarmActive) return;

  struct tm timeinfo;
  if (!getLocalTimeSafe(&timeinfo)) return;

  int mins = minutesToEventNow();
  int currentDay = timeinfo.tm_yday;

  if (mins == 10) {
    bool alreadyTriggered =
      lastAlarmDay == currentDay &&
      lastAlarmStartMinute == startMinutesFromMidnight;

    if (!alreadyTriggered) {
      startAlarm();
      lastAlarmDay = currentDay;
      lastAlarmStartMinute = startMinutesFromMidnight;
    }
  }
}

void setup() {
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(HAPTIC1_PIN, OUTPUT);
  pinMode(HAPTIC2_PIN, OUTPUT);

  pinMode(LED_R_PIN, OUTPUT);
  pinMode(LED_G_PIN, OUTPUT);
  pinMode(LED_B_PIN, OUTPUT);

  digitalWrite(BUZZER_PIN, LOW);
  digitalWrite(HAPTIC1_PIN, LOW);
  digitalWrite(HAPTIC2_PIN, LOW);

  analogWriteRange(255);
  setRgbColor(0, 0, 0);

  display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  display.clearDisplay();
  display.setTextColor(WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println("Starting...");
  display.display();

  connectWiFi();
  syncTime();
  fetchCalendarData();
  updateEventLed();

  lastFetch = millis();
  lastScreenSwitch = millis();
}

void loop() {
  if (WiFi.status() != WL_CONNECTED) {
    connectWiFi();
  }

  struct tm tempTime;
  if (!getLocalTimeSafe(&tempTime)) {
    syncTime();
  }

  // Refresh calendar data every 10 seconds
  if (millis() - lastFetch >= 10000UL) {
    fetchCalendarData();
    lastFetch = millis();
  }

  // Switch between the time screen and event screen every 3 seconds
  if (millis() - lastScreenSwitch >= 3000UL) {
    showTimeScreen = !showTimeScreen;
    lastScreenSwitch = millis();
  }

  checkAlarmTrigger();
  updateAlarm();
  updateEventLed();

  if (showTimeScreen) {
    drawTimeScreen();
  } else {
    drawEventScreen();
  }

  delay(100);
}
