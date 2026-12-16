#define ENABLE_USER_AUTH
#define ENABLE_DATABASE

#define ENABLE_SERVICE_AUTH
#define ENABLE_FIRESTORE


#include <Arduino.h>
#include <Wire.h>
#include "rgb_lcd.h"
#include "TM1637.h"
#include "INA219.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <FirebaseClient.h>
#include "ExampleFunctions.h"
#include <time.h>
#include <ESPAsyncWebServer.h>

#define WIFI_SSID "NO INTERNET ACCESS_2.4G"
#define WIFI_PASSWORD "december11"

#define Web_API_KEY "AIzaSyDrBusAlCgdFkA3QQXjmoY8nvqhGnTsYwQ"
#define REALTIME_DATABASE_URL "https://solar-charging-station-9346f-default-rtdb.asia-southeast1.firebasedatabase.app/"
#define USER_EMAIL "esp@gmail.com"
#define USER_PASS "123456"

#define FIRESTORE_PROJECT_ID "solar-charging-station-9346f"

//for threading
TaskHandle_t FirebaseTaskHandle;

SSL_CLIENT ssl_client;

//Firebase Configs
UserAuth user_auth(Web_API_KEY, USER_EMAIL, USER_PASS);
FirebaseApp app;
//WiFiClientSecure ssl_client;
using AsyncClientFirebase = AsyncClientClass;
AsyncClientFirebase aClient(ssl_client);

RealtimeDatabase realTimeDatabase;
Firestore::Documents Docs;
AsyncResult firestoreResult;

AsyncWebServer server(80);

const char* PARAM_MESSAGE = "message";

unsigned long lastSendTimeRealtime = 0;
unsigned long lastSendTimeFirestore = 0;
const unsigned long sendRealtimeDataInterval = 60 * 1000;
const unsigned long sendFirestoreDataInterval = 60 * 1000;
//const unsigned long sendInterval = 1000;

float harvestPower = 0.0;
float consumptionPower = 0.0;

// Pin Configs
const int coinAcceptor   = 19;  // Interrupt pin
const int buttonStation1 = 15;
const int buttonStation2 = 16;

const int clk1 = 18;  // TM1637 #1 CLK
const int dio1 = 5;   // TM1637 #1 DIO
const int clk2 = 32; // TM1637 #2 CLK
const int dio2 = 33;  // TM1637 #2 DIO


const int RELAY_STATION_1 = 27; // For Coin Acceptor
const int RELAY_STATION_2 = 17; // For Station 1
const int RELAY_STATION_3 = 26; // For Station 2

// --- CHARGING CONFIGURATION ---
const unsigned long SECONDS_PER_COIN = 60; // 60 seconds (1 minute) per coin pulse

// LCD & Displays
rgb_lcd lcd;
TM1637 timerStation1(clk1, dio1);
TM1637 timerStation2(clk2, dio2);

volatile int pulseCount = 0;
unsigned long lastPulseTime = 0;
const unsigned long DEBOUNCE_DELAY = 30; 
volatile unsigned long coinPowerOnTime = 0;
const unsigned long COIN_BOOT_IGNORE_TIME = 2500;
int totalCoinsInserted = 0;
int coinsCount = 0;
int station1SecondsToMinutes = 0;
int station2SecondsToMinutes = 0;
int totalRevenue;
bool coinAcceptorStatus = false;
bool isCoinInserted = false;

struct Station {
  unsigned long secondsLeft;
  bool isActive;
  int relayPin;
  TM1637* display;
  bool isDisabled;
};

Station st1 = {0, false, RELAY_STATION_3, &timerStation1, false};
Station st2 = {0, false, RELAY_STATION_2, &timerStation2, false};

unsigned long pendingTimeBuffer = 0; // Holds accumulated seconds from inserted coins
unsigned long lastTickTime = 0;

INA219 INA_Solar(0x40);
INA219 INA_Load(0x44);

const float BATTERY_MIN_V = 10.5; // 0% Capacity
const float BATTERY_MAX_V = 12.8; // 100% Capacity

struct PowerData {
  float solarVoltageV;
  float solarCurrentmA;
  float solarPowermW;

  float loadVoltageV;
  float loadCurrentmA;
  float loadPowermW;

  float netCurrentmA; // Positive = Battery Charging, Negative = Battery Draining
  float batteryPercent;
};

// NTP Server configurations
const char* ntpServer = "pool.ntp.org";
const char* TZ_Manila_Time = "PHT-8";
//const long  gmtOffset_sec = 28800;     // Your Timezone in seconds (e.g., UTC+8 = 8 * 3600)
//const int   daylightOffset_sec = 0;    // Set to 3600 if your area uses Daylight Saving Time

void showTimeOnDisplay(TM1637* display, unsigned long totalSeconds);
void updateLCDDisplay();
void printPowerData();
PowerData readPowerData();
void addTime();
bool isCoinAcceptorPoweredOn();
String getTimestampString(uint64_t sec, uint32_t nano);

//firebase function
void sendCoinActivityToFirestore(int coinsCount, int chargingDurationSecs, String chargingPortName, int totalCoinsInserted, int totalRevenue);
void sendEnergyDataToFirestore(double powerHarvested, double powerConsumed);
void create_document_async(Document<Values::Value> &doc, const String &documentPath);
void processData(AsyncResult &aResult);
void sendNotificationToFirestore();
void saveDataForCompletedSession(String moduleName, int durationInMinutes);
void notFound(AsyncWebServerRequest *request);
bool getCoinAcceptorStatus();

void firebaseTaskCode(void *pvParameters);

void IRAM_ATTR coinPulseISR() {
  unsigned long currentTime = millis();
  if (currentTime - coinPowerOnTime < COIN_BOOT_IGNORE_TIME) {
    return; // Discard phantom pulse caused by power-on signal drop
  }

  if (currentTime - lastPulseTime > DEBOUNCE_DELAY) {
    pulseCount++;
    lastPulseTime = currentTime;
  }
}

void notFound(AsyncWebServerRequest *request) {
    request->send(404, "text/plain", "Not found");
}


bool getCoinAcceptorStatus() {
  bool status = false;
  status = realTimeDatabase.get<bool>(aClient, "/solarcharge/coin_acceptor/is_enabled");
  return status;
}

void setup() {
  Serial.begin(115200);
  Wire.begin();
  lcd.begin(16, 2);
  lcd.setRGB(255, 255, 0);

  Serial.println("\n--- DUAL INA219 POWER HARVEST & CONSUMPTION MONITOR ---");
  if (!INA_Solar.begin())
  {
    Serial.println("Error: INA219 Solar (0x40) not detected!");
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("SOLAR SENSOR ERROR!");
    while (1);
  }

  INA_Solar.setMaxCurrentShunt(5, 0.002);

  if (!INA_Load.begin())
  {
    Serial.println("Error: INA219 Load (0x44) not detected!");
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("BATTERY SENSOR ERROR!");
    while(1);
  }
  INA_Load.setMaxCurrentShunt(5, 0.002);

  Serial.println("Sensors Initialized Successfully.\n");

  delay(500);

  pinMode(coinAcceptor, INPUT_PULLUP); 
  pinMode(buttonStation1, INPUT_PULLUP);
  pinMode(buttonStation2, INPUT_PULLUP);
  
  pinMode(st1.relayPin, OUTPUT);
  digitalWrite(st1.relayPin, HIGH);
  
  pinMode(st2.relayPin, OUTPUT);
  digitalWrite(st2.relayPin, HIGH);

  attachInterrupt(digitalPinToInterrupt(coinAcceptor), coinPulseISR, FALLING);

  lcd.setCursor(0, 0);
  lcd.print("SYSTEM BOOTING...");
  lcd.setCursor(0, 1);
  lcd.print("PLEASE WAIT...");

  timerStation1.init();
  timerStation1.set(BRIGHT_TYPICAL);
  //timerStation1.displayNum(0);
  timerStation1.display(3, 0);

  timerStation2.init();
  timerStation2.set(BRIGHT_TYPICAL);
  timerStation2.display(3, 0);

  pinMode(RELAY_STATION_1, OUTPUT);
  
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("Connecting to Wi-Fi");
  while (WiFi.status() != WL_CONNECTED)    {
    Serial.print(".");
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("WAITING FOR WiFi");
    //WiFi.reconnect();
  }

  Serial.println();
  Serial.println(WiFi.localIP());

  //configuring Time
  configTzTime(TZ_Manila_Time, ntpServer);
  struct tm timeinfo;
  while (!getLocalTime(&timeinfo)) {
    Serial.println("Waiting for NTP time sync...");
    delay(1000);
  }
  Serial.println("Time Synchronized for PH!");

  ssl_client.setInsecure();
  ssl_client.setTimeout(1000);
  ssl_client.setHandshakeTimeout(5);

  initializeApp(aClient, app, getAuth(user_auth), processData, "🔐 authTask");
  app.getApp<RealtimeDatabase>(realTimeDatabase);
  app.getApp<Firestore::Documents>(Docs);
  realTimeDatabase.url(REALTIME_DATABASE_URL);
  
  server.on("/control", HTTP_GET, [] (AsyncWebServerRequest *request) {
      String message;
      if (request->hasParam(PARAM_MESSAGE)) {
          message = request->getParam(PARAM_MESSAGE)->value();
          Serial.println("Coin Acceptor Status Change:");
          Serial.println(message);

          if(message == "true") {
            digitalWrite(RELAY_STATION_1, LOW);
          }
          else if (message == "false"){
             digitalWrite(RELAY_STATION_1, HIGH);
          }
         
      } else {
          message = "No message sent";
      }
      request->send(200, "text/plain", "Coin Acceptor Status: " + message);
  });

  server.on("/settings", HTTP_GET, [] (AsyncWebServerRequest *request) {
    String station = "";
    String enabled = "";

    if (request->hasParam("station")) {
        station = request->getParam("station")->value();
    }

    if (request->hasParam("enabled")) {
        enabled = request->getParam("enabled")->value();
    }

    if(station == "1") {
      if(enabled == "false") {
        st1.isDisabled = false;
      } else {
        st1.isDisabled = true;
      }
    }
    else if(station == "2") {
      if(enabled == "false") {
        st2.isDisabled = false;
      } else {
        st2.isDisabled = true;
      }
    }
    
    request->send(200, "text/plain", "Successfully received");
  });

  
  server.on("/reset", HTTP_GET, [](AsyncWebServerRequest *request) {
      if (!request) return;
      totalRevenue = 0;
      coinsCount = 0;

      request->send(200, "text/plain", "Successfully received");
  });

  server.onNotFound(notFound);
  server.begin();

  delay(1000);

  while(!app.ready()) {
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("FETCHING DATA...");

    app.loop();
    yield(); 
  }

  if(app.ready()) {

    realTimeDatabase.set<bool>(aClient, "/solarcharge/charging_ports/station1/enabled", false, processData, "station1Status");
    realTimeDatabase.set<float>(aClient, "/solarcharge/charging_ports/station1/duration", 0, processData, "station1Time");
    realTimeDatabase.set<bool>(aClient, "/solarcharge/charging_ports/station2/enabled", false, processData, "station2Status");
    realTimeDatabase.set<float>(aClient, "/solarcharge/charging_ports/station2/duration", 0, processData, "station2Time");

    delay(2000);

    coinsCount = realTimeDatabase.get<int>(aClient, "/solarcharge/coin_acceptor/total_coins");
    totalRevenue = realTimeDatabase.get<int>(aClient, "/solarcharge/coin_acceptor/total_revenue");

    st1.isDisabled = realTimeDatabase.get<int>(aClient, "/solarcharge/charging_ports/station1/maintenance");
    st2.isDisabled = realTimeDatabase.get<int>(aClient, "/solarcharge/charging_ports/station2/maintenance");

    coinAcceptorStatus = getCoinAcceptorStatus();
  }
  
  Serial.println("Coin Count:");
  Serial.println(coinsCount);

  Serial.println("Total Revenue:");
  Serial.println(totalRevenue);

  Serial.println("Coin Acceptor Status:");
  Serial.println(coinAcceptorStatus);

  if(coinAcceptorStatus) {
    digitalWrite(RELAY_STATION_1, LOW);
  }
  else {
    digitalWrite(RELAY_STATION_1, HIGH);
  }

  delay(2000);

  //display default lcd text
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("CHARGING STATION");
  lcd.setCursor(0, 1);
  lcd.print("INSERT COIN...  ");

  //addition for threading
  xTaskCreatePinnedToCore(
    firebaseTaskCode,   
    "FirebaseTask",     
    10000,              
    NULL,               
    1,                  
    &FirebaseTaskHandle,
    0                   
  );
}

void loop() {
  bool coinAcceptorPoweredOn = isCoinAcceptorPoweredOn();

  if (pulseCount > 0 && coinAcceptorPoweredOn) {
      isCoinInserted = true;
      noInterrupts();
      int pulses = pulseCount;
      pulseCount = 0;
      interrupts();
      totalCoinsInserted += pulses;
      totalRevenue += pulses;
      unsigned long addedTime = pulses * SECONDS_PER_COIN;
      pendingTimeBuffer += addedTime;
      Serial.print("Coin Detected! Pending time buffer: ");
      Serial.print(pendingTimeBuffer);
      Serial.println(" seconds.");
      
      updateLCDDisplay();
  }

  if(isCoinInserted) {
    
    isCoinInserted = false;
    
  }

  if(st1.isDisabled == true) {
    timerStation1.displayNum(0);
  }
  else {
    if (digitalRead(buttonStation1) == LOW && pendingTimeBuffer > 0) {
      if (pendingTimeBuffer > 0) {
        st1.secondsLeft += pendingTimeBuffer; // Add buffer to existing time
        coinsCount++;
        st1.isActive = true;
        digitalWrite(st1.relayPin, LOW); // Turn ON Charger
        
        Serial.print("Station 1 updated. Time left: ");
        Serial.println(st1.secondsLeft);
        
        pendingTimeBuffer = 0; // Reset pending buffer after transfer
        showTimeOnDisplay(st1.display, st1.secondsLeft);
        updateLCDDisplay();
  
        sendCoinActivityToFirestore(coinsCount, st1.secondsLeft, "Station 1", totalCoinsInserted, totalRevenue);
  
        if(app.ready()) {
          station1SecondsToMinutes = st1.secondsLeft / 60;
          realTimeDatabase.set<bool>(aClient, "/solarcharge/charging_ports/station1/enabled", st1.isActive, processData, "station1Status");
          realTimeDatabase.set<float>(aClient, "/solarcharge/charging_ports/station1/duration", station1SecondsToMinutes, processData, "station1Time");
        }
      }

      totalCoinsInserted = 0;
    }
  }

  if(st2.isDisabled == true) {
    timerStation2.displayNum(0);
  }
  else {
    if (digitalRead(buttonStation2) == LOW && pendingTimeBuffer > 0) {
      if (pendingTimeBuffer > 0) {
        st2.secondsLeft += pendingTimeBuffer; // Add buffer to existing time
        coinsCount++;
        st2.isActive = true;
        digitalWrite(st2.relayPin, LOW); // Turn ON Charger
        
        Serial.print("Station 2 updated. Time left: ");
        Serial.println(st2.secondsLeft);
        
        pendingTimeBuffer = 0; // Reset pending buffer after transfer
        showTimeOnDisplay(st2.display, st2.secondsLeft);
        updateLCDDisplay();
  
        sendCoinActivityToFirestore(coinsCount, st2.secondsLeft, "Station 2", totalCoinsInserted, totalRevenue);
  
        if(app.ready()) {
          station2SecondsToMinutes = st2.secondsLeft / 60;
          realTimeDatabase.set<bool>(aClient, "/solarcharge/charging_ports/station2/enabled", st2.isActive, processData, "station2Status");
          realTimeDatabase.set<float>(aClient, "/solarcharge/charging_ports/station2/duration", station2SecondsToMinutes, processData, "station2Time");
        }
      }
      totalCoinsInserted = 0;
    }
  }

  if (millis() - lastTickTime >= 1000) {
    lastTickTime = millis();

    // Station 1 Countdown
    if (st1.isActive && st1.secondsLeft > 0) {
      st1.secondsLeft--;
      showTimeOnDisplay(st1.display, st1.secondsLeft);

      if (st1.secondsLeft == 0) {
        st1.isActive = false;
        digitalWrite(st1.relayPin, HIGH); // Turn OFF Charger
        Serial.println("Station 1 finished.");

        saveDataForCompletedSession("Station 1", station1SecondsToMinutes);
        updateLCDDisplay();
        station1SecondsToMinutes = 0;

        if(app.ready()) {
          realTimeDatabase.set<bool>(aClient, "/solarcharge/charging_ports/station1/enabled", st1.isActive, processData, "station1Status");
          realTimeDatabase.set<float>(aClient, "/solarcharge/charging_ports/station1/duration", station1SecondsToMinutes, processData, "station1Time");
        }
      }
    }

    // Station 2 Countdown
    if (st2.isActive && st2.secondsLeft > 0) {
      st2.secondsLeft--;
      showTimeOnDisplay(st2.display, st2.secondsLeft);

      if (st2.secondsLeft == 0) {
        st2.isActive = false;
        digitalWrite(st2.relayPin, HIGH); // Turn OFF Charger
        Serial.println("Station 2 finished.");

        saveDataForCompletedSession("Station 2", station2SecondsToMinutes);
        updateLCDDisplay();
        station2SecondsToMinutes = 0;

         if(app.ready()) {
          realTimeDatabase.set<bool>(aClient, "/solarcharge/charging_ports/station2/enabled", st2.isActive, processData, "station2Status");
          realTimeDatabase.set<float>(aClient, "/solarcharge/charging_ports/station2/duration", station2SecondsToMinutes, processData, "station2Time");
        }
      }
    }
  }

  app.loop();
  delay(10);
}

void showTimeOnDisplay(TM1637* display, unsigned long totalSeconds) {
  unsigned int minutes = totalSeconds / 60;
  unsigned int seconds = totalSeconds % 60;
  int displayValue = (minutes * 100) + seconds;
  if(displayValue != 0) {
    display->displayNum(displayValue);
  } else {
    display->display(3, 0);
  }
  display->point(true);
  //display->displayNum(displayValue);
}

void updateLCDDisplay() {
  lcd.clear();
  
  if (pendingTimeBuffer > 0) {
    lcd.setCursor(0, 0);
    lcd.print("CREDIT: ");
    lcd.print(pendingTimeBuffer / 60);
    lcd.print(" MINS");
    lcd.setCursor(0, 1);
    lcd.print("SELECT STATION..");
  } 
  else if (st1.isActive || st2.isActive) {
    lcd.setCursor(0, 0);
    lcd.print("CHARGING ACTIVE");
    lcd.setCursor(0, 1);
    lcd.print("INSERT COIN... ");
  } 
  else {
    lcd.setCursor(0, 0);
    lcd.print("CHARGING STATION");
    lcd.setCursor(0, 1);
    lcd.print("INSERT COIN...  ");
  }
}

void printPowerData() {
  PowerData pData = readPowerData();

  Serial.println("=================================================");

  Serial.println("[ SOLAR HARVEST (IN) ]");
  Serial.print("  Voltage : ");
  Serial.print(pData.solarVoltageV, 2);
  Serial.println(" V");
  Serial.print("  Current : ");
  Serial.print(pData.solarCurrentmA, 2);
  Serial.println(" mA");
  Serial.print("  Power   : ");
  Serial.print(pData.solarPowermW / 1000.0, 2);
  Serial.println(" W");

  Serial.println("-------------------------------------------------");

  Serial.println("[ SYSTEM CONSUMPTION (OUT) ]");
  Serial.print("  Voltage : ");
  Serial.print(pData.loadVoltageV, 2);
  Serial.println(" V");
  Serial.print("  Current : ");
  Serial.print(pData.loadCurrentmA, 2);
  Serial.println(" mA");
  Serial.print("  Power   : ");
  Serial.print(pData.loadPowermW / 1000.0, 2);
  Serial.println(" W");

  Serial.println("-------------------------------------------------");

  Serial.println("[ NET POWER BALANCE ]");
  Serial.print("  Battery Level : ");
  Serial.print(pData.batteryPercent, 1);
  Serial.println(" %");

  if (pData.netCurrentmA >= 0)
  {
    Serial.print("  Net Status    : CHARGING (+");
    Serial.print(pData.netCurrentmA, 2);
    Serial.println(" mA)");
  }
  else
  {
    Serial.print("  Net Status    : DISCHARGING (");
    Serial.print(pData.netCurrentmA, 2);
    Serial.println(" mA)");
  }

  Serial.println("=================================================\n");

  if(pData.batteryPercent <= 20) {
    sendNotificationToFirestore();
  }

  //delay(1000); // 1 Second interval
}

PowerData readPowerData() {
  PowerData data;

  data.solarVoltageV  = INA_Solar.getBusVoltage();
  data.solarCurrentmA = INA_Solar.getCurrent_mA();
  data.solarPowermW   = INA_Solar.getPower_mW();

  data.loadVoltageV   = INA_Load.getBusVoltage();
  data.loadCurrentmA  = INA_Load.getCurrent_mA();
  data.loadPowermW    = INA_Load.getPower_mW();

  data.netCurrentmA   = data.solarCurrentmA - data.loadCurrentmA;

  float pct = ((data.loadVoltageV - BATTERY_MIN_V) / (BATTERY_MAX_V - BATTERY_MIN_V)) * 100.0;
  if (pct > 100.0) pct = 100.0;
  if (pct < 0.0)   pct = 0.0;
  data.batteryPercent = pct;

  return data;
}


void processData(AsyncResult &aResult)
{
  if (!aResult.isResult())
    return;

  if (aResult.isEvent())
  {
    Firebase.printf("Event task: %s, msg: %s, code: %d\n", aResult.uid().c_str(), aResult.eventLog().message().c_str(), aResult.eventLog().code());
  }

  if (aResult.isDebug())
  {
    Firebase.printf("Debug task: %s, msg: %s\n", aResult.uid().c_str(), aResult.debug().c_str());
  }

  if (aResult.isError())
  {
    Firebase.printf("Error task: %s, msg: %s, code: %d\n", aResult.uid().c_str(), aResult.error().message().c_str(), aResult.error().code());
  }

  if (aResult.available())
  {
    Firebase.printf("task: %s, payload: %s\n", aResult.uid().c_str(), aResult.c_str());
  }
}

bool isCoinAcceptorPoweredOn() {
  
  int relayState = digitalRead(RELAY_STATION_1);
  int signalPinState = digitalRead(coinAcceptor);

  // If the relay is active (supplying power) AND the signal line isn't shorted to GND
  if (relayState == LOW && signalPinState == HIGH) {
    return true; // Powered on and healthy standby state
  } 
  
  return false;
}

String getTimestampString(uint64_t sec, uint32_t nano)
{
    if (sec > 0x3afff4417f)
        sec = 0x3afff4417f;

    if (nano > 0x3b9ac9ff)
        nano = 0x3b9ac9ff;

    time_t now;
    struct tm ts;
    char buf[80];
    now = sec;
    ts = *localtime(&now);

    String format = "%Y-%m-%dT%H:%M:%S";

    if (nano > 0)
    {
        String fraction = String(double(nano) / 1000000000.0f, 9);
        fraction.remove(0, 1);
        format += fraction;
    }
    format += "Z";

    strftime(buf, sizeof(buf), format.c_str(), &ts);
    return buf;
}

void create_document_async(Document<Values::Value> &doc, const String &documentPath)
{
    Serial.println("Creating a document... ");
    Docs.createDocument(aClient, Firestore::Parent(FIRESTORE_PROJECT_ID), documentPath, DocumentMask(), doc, processData, "createDocumentTask");
}

void sendCoinActivityToFirestore(int coinsCount, int chargingDurationSecs, String chargingPortName, int totalCoinsInserted, int totalRevenue) {
    
    String collPath = "coin_activity";

    int convertToMin = chargingDurationSecs / 60;

    Values::IntegerValue amountVal(totalCoinsInserted);
    Values::IntegerValue durationVal(convertToMin);
    Values::StringValue chargingPortVal(chargingPortName);
    
    // timestamp field (using a standard ISO string format or helper)
    time_t now = time(nullptr); 
    Values::TimestampValue timestampVal(getTimestampString(now, 0)); 

    // Assemble into a Firestore Document
    Document<Values::Value> coinDoc("amount", Values::Value(amountVal));
    coinDoc.add("charging_duration", Values::Value(durationVal))
           .add("timestamp", Values::Value(timestampVal))
           .add("charging_port", Values::Value(chargingPortVal));

    if (app.ready()){ 
        realTimeDatabase.set<int>(aClient, "/solarcharge/coin_acceptor/total_coins", coinsCount, processData, "coinsCount");
        realTimeDatabase.set<int>(aClient, "/solarcharge/coin_acceptor/total_revenue", totalRevenue, processData, "coinsTotal");
    }

    create_document_async(coinDoc, collPath);
}

void sendEnergyDataToFirestore(double powerHarvested, double powerConsumed) {
    String collPath = "energyLog";

    Values::DoubleValue harvestedValue(powerHarvested);
    Values::DoubleValue consumedValue(powerConsumed);
    time_t now = time(nullptr); 
    Values::TimestampValue timestampVal(getTimestampString(now, 0)); 

    Document<Values::Value> energyDoc("harvested", Values::Value(harvestedValue));
    energyDoc.add("consumed", Values::Value(consumedValue))
           .add("timestamp", Values::Value(timestampVal));

    create_document_async(energyDoc, collPath);
}

void saveDataForCompletedSession(String moduleName, int durationInMinutes) {
    String collPath = "completedSession";

    Values::IntegerValue durationInMinutesVal(durationInMinutes);
    Values::StringValue moduleNameVal(moduleName);
    time_t now = time(nullptr); 
    Values::TimestampValue timestampVal(getTimestampString(now, 0)); 

    Document<Values::Value> sessionDoc("module", Values::Value(moduleNameVal));
    sessionDoc.add("duration", Values::Value(durationInMinutesVal))
           .add("timestamp", Values::Value(timestampVal));

    create_document_async(sessionDoc, collPath);
}
void sendNotificationToFirestore() {
    String collPath = "notifications";
    String messageVal = "Battery level reached at 20%";
    String titleVal = "Low Battery Level";
    String typeVal = "Critical";

    Values::IntegerValue categoryData(2);
    Values::StringValue messageData(messageVal.c_str());
    Values::StringValue titleData(titleVal.c_str());
    Values::StringValue typeData(typeVal.c_str());

    time_t now = time(nullptr);
    Values::TimestampValue timestampVal(getTimestampString(now, 0));
    Document<Values::Value> notificationDoc("createdAt", Values::Value(timestampVal));

    notificationDoc.add("category", Values::Value(categoryData))
                   .add("message", Values::Value(messageData))
                   .add("title", Values::Value(titleData))
                   .add("type", Values::Value(typeData));


    create_document_async(notificationDoc, collPath);
}

void firebaseTaskCode(void *pvParameters) {
  for (;;) {
    if (app.ready()) {
      unsigned long currentTime = millis();
      
      if (currentTime - lastSendTimeRealtime >= sendRealtimeDataInterval) {
        lastSendTimeRealtime = currentTime;
        PowerData pData = readPowerData();

        realTimeDatabase.set<float>(aClient, "/solarcharge/battery/current", pData.loadCurrentmA, processData, "batteryCurrent");
        realTimeDatabase.set<float>(aClient, "/solarcharge/battery/percentage", pData.batteryPercent, processData, "batteryPercentage");
        realTimeDatabase.set<float>(aClient, "/solarcharge/battery/voltage", pData.loadVoltageV, processData, "batteryVoltage");

        realTimeDatabase.set<float>(aClient, "/solarcharge/solar/current", pData.solarCurrentmA, processData, "solarCurrent");
        realTimeDatabase.set<float>(aClient, "/solarcharge/solar/power", pData.solarPowermW, processData, "solarPower");
        realTimeDatabase.set<float>(aClient, "/solarcharge/solar/voltage", pData.solarVoltageV, processData, "solarVoltage");
      }

      if (currentTime - lastSendTimeFirestore >= sendFirestoreDataInterval) {
        lastSendTimeFirestore = currentTime;
        PowerData pData = readPowerData();
        sendEnergyDataToFirestore(pData.solarPowermW, pData.loadPowermW);
        printPowerData();
      }
    }
    app.loop();

    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
}