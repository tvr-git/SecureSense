#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <RTClib.h>
#include <Keypad.h>
#include <SPI.h>
#include <SD.h>

LiquidCrystal_I2C lcd(0x27, 16, 2);
RTC_DS3231 rtc;

#define PIR_PIN 2
#define BUZZER 3
#define SD_CS 10

// ---------- Config ----------
const String PASSWORD = "1346";

const unsigned long WARMUP_DURATION_MS  = 30000UL; // PIR settle time on boot
const unsigned long ALARM_DURATION_MS   = 5000UL;  // how long the siren sounds
const unsigned long MESSAGE_DURATION_MS = 1500UL;  // "Correct Pass" / "Wrong Pass" display time
const unsigned long LOCKOUT_DURATION_MS = 30000UL; // keypad freeze after too many wrong tries
const int WRONG_ATTEMPT_LIMIT           = 3;
const unsigned long STATUS_INTERVAL_MS  = 1000UL;  // dashboard heartbeat rate
const unsigned long DISPLAY_REFRESH_MS  = 500UL;   // throttle for live LCD screens

// ---------- State machine ----------
enum SystemMode { MODE_WARMUP, MODE_IDLE, MODE_ARMED, MODE_ALARM, MODE_LOCKOUT, MODE_MESSAGE };

SystemMode mode = MODE_WARMUP;
SystemMode messageReturnMode = MODE_IDLE;

bool armed = false;
bool sdAvailable = false;
String entered = "";
int wrongAttempts = 0;

unsigned long warmupStartedAt = 0;
unsigned long alarmStartedAt = 0;
unsigned long lockoutUntil = 0;
unsigned long modeEnteredAt = 0;

unsigned long lastStatusSend = 0;
unsigned long lastLcdRefresh = 0;

bool buzzerActive = false;
unsigned long buzzerOffAt = 0;

const byte ROWS = 4;
const byte COLS = 4;

char keys[ROWS][COLS] = {
  {'1','2','3','A'},
  {'4','5','6','B'},
  {'7','8','9','C'},
  {'*','0','#','D'}
};

byte rowPins[ROWS] = {6,7,8,9};
byte colPins[COLS] = {A3,A2,A1,A0};

Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);

// ---------- Helpers ----------

String timeString(DateTime now)
{
  String s = "";
  if(now.hour()<10) s += "0";
  s += String(now.hour());
  s += ":";
  if(now.minute()<10) s += "0";
  s += String(now.minute());
  s += ":";
  if(now.second()<10) s += "0";
  s += String(now.second());
  return s;
}

String dateString(DateTime now)
{
  String s = "";
  s += String(now.day());
  s += "/";
  s += String(now.month());
  s += "/";
  s += String(now.year());
  return s;
}

void logToSD(String eventText, DateTime now)
{
  if(!sdAvailable) return;
  File logFile = SD.open("events.txt", FILE_WRITE);
  if(logFile)
  {
    logFile.print(dateString(now));
    logFile.print(" ");
    logFile.print(timeString(now));
    logFile.print(" - ");
    logFile.println(eventText);
    logFile.close();
  }
}

// Every notable thing that happens goes through here: logs to SD (if present)
// and streams an EVENT line to the dashboard over Serial.
void sendEvent(String eventText)
{
  DateTime now = rtc.now();
  logToSD(eventText, now);

  Serial.print("EVENT,");
  Serial.print(eventText);
  Serial.print(",");
  Serial.print(timeString(now));
  Serial.print(",");
  Serial.println(dateString(now));
}

String modeName(SystemMode m)
{
  switch(m)
  {
    case MODE_WARMUP:  return "WARMUP";
    case MODE_IDLE:    return "IDLE";
    case MODE_ARMED:   return "ARMED";
    case MODE_ALARM:   return "ALARM";
    case MODE_LOCKOUT: return "LOCKOUT";
    default:           return "MESSAGE";
  }
}

void sendStatus()
{
  DateTime now = rtc.now();
  int pirState = digitalRead(PIR_PIN);
  unsigned long lockoutRemainSec = (mode == MODE_LOCKOUT && lockoutUntil > millis())
                                      ? (lockoutUntil - millis()) / 1000UL
                                      : 0UL;

  Serial.print("STATUS,");
  Serial.print(armed ? "1" : "0");
  Serial.print(",");
  Serial.print(pirState == HIGH ? "1" : "0");
  Serial.print(",");
  Serial.print(timeString(now));
  Serial.print(",");
  Serial.print(dateString(now));
  Serial.print(",");
  Serial.print(sdAvailable ? "1" : "0");
  Serial.print(",");
  Serial.print(modeName(mode));
  Serial.print(",");
  Serial.println(lockoutRemainSec);
}

// Non-blocking buzzer: start a tone and remember when to stop it.
// Never call delay() for sound - the main loop checks buzzerOffAt every pass.
void startBuzzer(unsigned int freq, unsigned long durationMs)
{
  tone(BUZZER, freq);
  buzzerActive = true;
  buzzerOffAt = millis() + durationMs;
}

void handleBuzzerTimeout(unsigned long ms)
{
  if(buzzerActive && ms >= buzzerOffAt)
  {
    noTone(BUZZER);
    buzzerActive = false;
  }
}

// ---------- Mode handlers ----------

void enterIdleDisplay()
{
  lcd.clear();
  lcd.print("Enter Pass");
}

void enterArmedDisplay()
{
  lcd.clear();
  lcd.print("SYSTEM ARMED");
  lastLcdRefresh = 0; // force an immediate live refresh next loop
}

void handleWarmup(unsigned long ms)
{
  unsigned long elapsed = ms - warmupStartedAt;

  if(elapsed >= WARMUP_DURATION_MS)
  {
    mode = MODE_IDLE;
    sendEvent("SYSTEM READY");
    enterIdleDisplay();
    return;
  }

  if(ms - lastLcdRefresh >= 1000UL)
  {
    lastLcdRefresh = ms;
    unsigned long remain = (WARMUP_DURATION_MS - elapsed) / 1000UL;
    lcd.clear();
    lcd.print("Warming Up");
    lcd.setCursor(0,1);
    lcd.print(String(remain) + "s remain");
  }
}

void handleLockout(unsigned long ms)
{
  if(ms >= lockoutUntil)
  {
    mode = MODE_IDLE;
    wrongAttempts = 0;
    sendEvent("KEYPAD LOCKOUT ENDED");
    enterIdleDisplay();
    return;
  }

  if(ms - lastLcdRefresh >= 1000UL)
  {
    lastLcdRefresh = ms;
    unsigned long remain = (lockoutUntil - ms) / 1000UL;
    lcd.clear();
    lcd.print("LOCKED OUT");
    lcd.setCursor(0,1);
    lcd.print(String(remain) + "s remain");
  }
}

void handleMessage(unsigned long ms)
{
  if(ms - modeEnteredAt >= MESSAGE_DURATION_MS)
  {
    mode = messageReturnMode;
    if(mode == MODE_ARMED) enterArmedDisplay();
    else enterIdleDisplay();
  }
}

void handleAlarmTimeout(unsigned long ms)
{
  if(ms - alarmStartedAt >= ALARM_DURATION_MS)
  {
    mode = armed ? MODE_ARMED : MODE_IDLE;
    if(mode == MODE_ARMED) enterArmedDisplay();
    else enterIdleDisplay();
  }
}

void refreshArmedDisplay(unsigned long ms)
{
  if(ms - lastLcdRefresh < DISPLAY_REFRESH_MS) return;
  lastLcdRefresh = ms;

  DateTime now = rtc.now();

  lcd.setCursor(0,0);
  if(now.hour()<10) lcd.print("0");
  lcd.print(now.hour());
  lcd.print(":");
  if(now.minute()<10) lcd.print("0");
  lcd.print(now.minute());
  lcd.print(" ");

  lcd.setCursor(0,1);
  lcd.print(digitalRead(PIR_PIN) ? "Motion: YES   " : "Motion: NO    ");
}

void triggerAlarm(unsigned long ms)
{
  mode = MODE_ALARM;
  alarmStartedAt = ms;
  startBuzzer(1000, ALARM_DURATION_MS);
  sendEvent("INTRUSION DETECTED");

  DateTime now = rtc.now();
  lcd.clear();
  lcd.print("INTRUDER!");
  lcd.setCursor(0,1);
  lcd.print(timeString(now));
}

void checkPir(unsigned long ms)
{
  if(digitalRead(PIR_PIN) == HIGH)
  {
    triggerAlarm(ms);
  }
}

void showMaskedEntry()
{
  lcd.setCursor(0,1);
  lcd.print("                ");
  lcd.setCursor(0,1);
  for(unsigned int i=0; i<entered.length(); i++) lcd.print("*");
}

void handleCorrectPassword(unsigned long ms, bool wasAlarm)
{
  if(wasAlarm)
  {
    // Silence the siren immediately - the whole point of staying responsive
    // during an alarm is letting the owner shut it off right away.
    noTone(BUZZER);
    buzzerActive = false;
  }

  wrongAttempts = 0;
  armed = !armed;
  sendEvent(armed ? "SYSTEM ARMED" : "SYSTEM DISARMED");
  startBuzzer(1500, 500);

  lcd.clear();
  lcd.print("Correct Pass");

  mode = MODE_MESSAGE;
  modeEnteredAt = ms;
  messageReturnMode = armed ? MODE_ARMED : MODE_IDLE;
}

void handleWrongPassword(unsigned long ms, bool duringAlarm)
{
  wrongAttempts++;
  sendEvent("WRONG PASSWORD");

  // Don't fight the siren's tone if one is already sounding.
  if(!duringAlarm) startBuzzer(500, 1000);

  if(wrongAttempts >= WRONG_ATTEMPT_LIMIT)
  {
    mode = MODE_LOCKOUT;
    lockoutUntil = ms + LOCKOUT_DURATION_MS;
    sendEvent("KEYPAD LOCKED OUT");
    lcd.clear();
    lcd.print("LOCKED OUT");
    lcd.setCursor(0,1);
    lcd.print(String(LOCKOUT_DURATION_MS/1000UL) + "s remain");
  }
  else
  {
    lcd.clear();
    lcd.print("Wrong Pass");
    lcd.setCursor(0,1);
    lcd.print(String(wrongAttempts) + "/" + String(WRONG_ATTEMPT_LIMIT) + " attempts");

    mode = MODE_MESSAGE;
    modeEnteredAt = ms;
    messageReturnMode = armed ? MODE_ARMED : MODE_IDLE;
  }
}

void handleKeypad(unsigned long ms)
{
  char key = keypad.getKey();
  if(!key) return;

  Serial.print("Key Pressed: ");
  Serial.println(key);

  bool inAlarm = (mode == MODE_ALARM);

  if(key >= '0' && key <= '9')
  {
    entered += key;
    if(!inAlarm) showMaskedEntry(); // keep showing INTRUDER view during an alarm
  }
  else if(key == '*')
  {
    entered = "";
    if(!inAlarm)
    {
      lcd.clear();
      lcd.print("Cleared");
      mode = MODE_MESSAGE;
      modeEnteredAt = ms;
      messageReturnMode = armed ? MODE_ARMED : MODE_IDLE;
    }
  }
  else if(key == 'D')
  {
    Serial.print("Entered Password: ");
    Serial.println(entered);

    if(entered == PASSWORD) handleCorrectPassword(ms, inAlarm);
    else handleWrongPassword(ms, inAlarm);

    entered = "";
  }
}

// ---------- Setup / loop ----------

void setup()
{
  pinMode(PIR_PIN, INPUT);
  pinMode(BUZZER, OUTPUT);

  Serial.begin(9600);

  lcd.init();
  lcd.backlight();

  if(!rtc.begin())
  {
    // Degrade gracefully instead of locking up the whole device: keep
    // going without timestamps rather than freezing forever.
    lcd.clear();
    lcd.print("RTC ERROR");
    lcd.setCursor(0,1);
    lcd.print("No timestamps");
    Serial.println("RTC not found - continuing without timestamps");
    delay(2000);
  }

  lcd.clear();
  lcd.print("Checking SD");

  sdAvailable = SD.begin(SD_CS);
  Serial.println(sdAvailable ? "SD Card Ready" : "SD Card Failed");

  delay(1000);

  lcd.clear();
  lcd.print("SecureSense");
  delay(1000);

  mode = MODE_WARMUP;
  warmupStartedAt = millis();
  lastLcdRefresh = 0;

  lcd.clear();
  lcd.print("Warming Up");
}

void loop()
{
  unsigned long ms = millis();

  handleBuzzerTimeout(ms);

  switch(mode)
  {
    case MODE_WARMUP:  handleWarmup(ms);  break;
    case MODE_LOCKOUT: handleLockout(ms); break;
    case MODE_MESSAGE: handleMessage(ms); break;
    case MODE_ALARM:   handleAlarmTimeout(ms); break;
    default: break; // MODE_IDLE / MODE_ARMED: nothing periodic needed here
  }

  // Keypad stays live in IDLE, ARMED, and even mid-ALARM so the owner can
  // always type the password to disarm - it's only frozen during WARMUP
  // (PIR not trustworthy yet) and LOCKOUT (too many wrong attempts).
  if(mode == MODE_IDLE || mode == MODE_ARMED || mode == MODE_ALARM)
  {
    handleKeypad(ms);
  }
  else
  {
    keypad.getKey(); // keep the library's internal state fresh, ignore input
  }

  // PIR monitoring runs whenever armed, regardless of keypad/lockout state -
  // an intrusion should never go undetected just because someone's mistyping
  // a password. Warmup and an already-active alarm are the only exceptions.
  if(armed && mode != MODE_ALARM && mode != MODE_WARMUP)
  {
    checkPir(ms);
  }

  if(mode == MODE_ARMED)
  {
    refreshArmedDisplay(ms);
  }

  if(ms - lastStatusSend >= STATUS_INTERVAL_MS)
  {
    sendStatus();
    lastStatusSend = ms;
  }
}
