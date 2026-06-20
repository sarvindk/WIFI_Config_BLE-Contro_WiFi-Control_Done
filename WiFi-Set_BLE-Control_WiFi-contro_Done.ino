#include <WiFi.h>
#include <Preferences.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <WebSocketsServer.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <PubSubClient.h>
#include <WiFiManager.h>

// ─── HARDWARE IDENTITIES & SECRETS ──────────────────────────────────────────

const String ESP_ID = "A130000";
const char* DEVICE_SECRET = "jdbfrf384fbqiwbef28o3r782goqfofbeiwyfv764e82qybyeficqwhdkvckxwy82eq73vex";

// ─── NETWORK CONFIGURATION ──────────────────────────────────────────────────

Preferences preferences;

// Default networks (same as your working code)

const static char defaultSSIDS[3][25] = {"UTL", "COFE_8451F", "COFE_Link"};
const static char defaultPasswords[3][25] = {"UTL12345", "12345678", "Cofe@123"};
const int numWifis = 3;

// WiFi management variables
unsigned long lastReconnectAttempt = 0;
bool wasConnected = false;
bool connectingInProgress = false;
unsigned long connectionStartTime = 0;
int currentNetworkIndex = 0;
bool hotspotStarted = false;
bool inConfigMode = false;
const unsigned long CONNECTION_TIMEOUT = 15000;

// LED pins
#define RED_LED 2
#define BLUE_LED 4
#define RESET_BUTTON 15

// Backend base URL
const char* BACKEND_BASE = "http://103.211.202.131/apis";
String backendTokenUrl;
String backendRegisterLocal;

const char* mqtt_server = "103.211.202.131";
const int mqtt_port = 1883;
const int WS_PORT = 8080;

// ─── SWITCH ENGINE DEFINITIONS ──────────────────────────────────────────────
#define SWITCH_COUNT 3

struct DeviceSwitch {
  int switchNo;
  int state;
  String lastSource;
};

DeviceSwitch switches[SWITCH_COUNT];
const int RELAY_PINS[SWITCH_COUNT] = { 5, 18, 19 };

// ─── STATE ──────────────────────────────────────────────────────────────────
String jwtDeviceToken = "";
unsigned long lastTelemetrySend = 0;
unsigned long lastHeartbeat = 0;
bool localRegistered = false;

const unsigned long TELEMETRY_INTERVAL_MS = 5000;
const unsigned long HEARTBEAT_INTERVAL_MS = 30000;

// ─── SERVICES ────────────────────────────────────────────────────────────────
//WebServer server(80);
WebSocketsServer webSocket = WebSocketsServer(WS_PORT);
WiFiClient espClient;
PubSubClient mqttClient(espClient);

BLECharacteristic* pTelemetryChar = nullptr;
BLECharacteristic* pStatusChar = nullptr;
bool bleConnected = false;
BLEServer* pServer = nullptr;

#define SERVICE_UUID "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define STATUS_CHAR_UUID "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
#define TELEMETRY_CHAR_UUID "6e400003-b5a3-f393-e0a9-e50e24dcca9e"
#define AUTH_CHAR_UUID "6e400004-b5a3-f393-e0a9-e50e24dcca9e"

// Forward Declarations
void broadcastSwitchStatus(int switchIndex);
void handleIncomingCommand(String jsonStr);
void setupBLE();
void initSwitchEngine();
void toggleSwitchInput(int switchNo, int state, String source);

// ════════════════════════════════════════════════════════════════════════════
//  WIFI MANAGEMENT FUNCTIONS (EXACTLY FROM YOUR WORKING CODE)
// ════════════════════════════════════════════════════════════════════════════
void IRAM_ATTR resetButtonISR() {
  static unsigned long lastInterrupt = 0;
  unsigned long currentMillis = millis();
  
  if (currentMillis - lastInterrupt > 1000) {
    hotspotStarted = true;
    lastInterrupt = currentMillis;
  }
}

void ledSearching() {
  static unsigned long lastBlink = 0;
  static bool ledState = false;
  if (millis() - lastBlink > 500) {
    lastBlink = millis();
    ledState = !ledState;
    digitalWrite(RED_LED, ledState);
    digitalWrite(BLUE_LED, LOW);
  }
}

void ledConnected() {
  digitalWrite(RED_LED, LOW);
  digitalWrite(BLUE_LED, HIGH);
}

void ledConnecting() {
  static unsigned long lastBlink = 0;
  static bool ledState = false;
  if (millis() - lastBlink > 200) {
    lastBlink = millis();
    ledState = !ledState;
    digitalWrite(RED_LED, ledState);
    digitalWrite(BLUE_LED, ledState);
  }
}

void ledConfigMode() {
  static unsigned long lastBlink = 0;
  static bool ledState = false;
  if (millis() - lastBlink > 300) {
    lastBlink = millis();
    ledState = !ledState;
    digitalWrite(RED_LED, ledState);
    digitalWrite(BLUE_LED, !ledState);
  }
}

bool connectToWiFi(const char* ssid, const char* password) {
  Serial.printf("\n🔄 Connecting to: %s\n", ssid);
  
  if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == String(ssid)) {
    Serial.println("Already connected to this network");
    return true;
  }
  
  WiFi.disconnect(true);
  delay(500);
  WiFi.mode(WIFI_OFF);
  delay(100);
  WiFi.mode(WIFI_STA);
  delay(100);
  WiFi.setAutoReconnect(false);
  WiFi.persistent(false);
  
  Serial.printf("Starting connection to: %s\n", ssid);
  WiFi.begin(ssid, password);
  
  connectionStartTime = millis();
  connectingInProgress = true;
  
  return false;
}

bool checkConnectionStatus() {
  if (!connectingInProgress) return false;
  
  wl_status_t status = WiFi.status();
  
  if (status == WL_CONNECTED) {
    Serial.printf("✅ Successfully connected to: %s\n", WiFi.SSID().c_str());
    Serial.printf("IP Address: %s\n", WiFi.localIP().toString().c_str());
    Serial.printf("RSSI: %d dBm\n", WiFi.RSSI());
    connectingInProgress = false;
    return true;
  }
  
  if (millis() - connectionStartTime > CONNECTION_TIMEOUT) {
    Serial.printf("❌ Timeout connecting to: %s\n", WiFi.SSID().c_str());
    
    switch(status) {
      case WL_IDLE_STATUS:
        Serial.println("Status: Idle");
        break;
      case WL_NO_SSID_AVAIL:
        Serial.println("Status: SSID not available");
        break;
      case WL_SCAN_COMPLETED:
        Serial.println("Status: Scan completed");
        break;
      case WL_CONNECT_FAILED:
        Serial.println("Status: Connection failed");
        break;
      case WL_CONNECTION_LOST:
        Serial.println("Status: Connection lost");
        break;
      case WL_DISCONNECTED:
        Serial.println("Status: Disconnected");
        break;
      default:
        Serial.printf("Status: Unknown (%d)\n", status);
        break;
    }
    
    WiFi.disconnect(true);
    delay(100);
    connectingInProgress = false;
  }
  
  return false;
}

int getNetworkCount() {
  int count = 0;
  
  preferences.begin("WifiCred", true);
  String savedSSID = preferences.getString("ssid", "");
  preferences.end();
  
  if (savedSSID != "") {
    count++;
  }
  
  count += numWifis;
  return count;
}

bool getNetworkAtIndex(int index, String &ssid, String &password) {
  int count = 0;
  
  preferences.begin("WifiCred", true);
  String savedSSID = preferences.getString("ssid", "");
  String savedPass = preferences.getString("password", "");
  preferences.end();
  
  if (savedSSID != "") {
    if (count == index) {
      ssid = savedSSID;
      password = savedPass;
      return true;
    }
    count++;
  }
  
  for (int i = 0; i < numWifis; i++) {
    if (count == index) {
      ssid = String(defaultSSIDS[i]);
      password = String(defaultPasswords[i]);
      return true;
    }
    count++;
  }
  
  return false;
}

void startWiFiManagerAP() {

  Serial.println("\n=== Starting WiFiManager Hotspot ===");

  if (bleConnected && pServer != nullptr) {
  pServer->disconnect(pServer->getConnId());
}

   BLEDevice::getAdvertising()->stop();
  delay(200);

  BLEDevice::deinit(true);
  delay(1000);

  Serial.println("[BLE] Stopped for WiFi configuration");


  webSocket.close();
delay(200);

  inConfigMode = true;
  connectingInProgress = false;
wasConnected = false;
lastReconnectAttempt = millis();
  
  
WiFi.disconnect(true, true);
delay(1000);

WiFi.mode(WIFI_OFF);
delay(500);

WiFi.mode(WIFI_AP);
delay(1000);

WiFi.setSleep(false);
delay(200);

Serial.println(WiFi.softAPIP());
Serial.println(WiFi.softAPSSID());
  
  WiFiManager *wm = new WiFiManager();
wm->setConfigPortalTimeout(120);
WiFi.setSleep(false);

wm->setDebugOutput(true);
wm->setConfigPortalBlocking(true);
wm->setCaptivePortalEnable(true);
wm->setConfigPortalTimeout(0);

bool res = wm->startConfigPortal("COFE-SETUP", "12345678");

  Serial.printf("WiFiManager Result: %d\n", res);
Serial.printf("SSID: %s\n", WiFi.SSID().c_str());
Serial.printf("IP: %s\n", WiFi.localIP().toString().c_str());
Serial.printf("PSK Length: %d\n", WiFi.psk().length());
  
  if (res) {
    Serial.println("\n✅ WiFi Connected Successfully");
    Serial.printf("SSID: %s\n", WiFi.SSID().c_str());
    Serial.printf("IP Address: %s\n", WiFi.localIP().toString().c_str());
    
    preferences.begin("WifiCred", false);
preferences.putString("ssid", WiFi.SSID());
preferences.end();

Serial.printf("Connected SSID: %s\n", WiFi.SSID().c_str());
Serial.printf("PSK Length: %d\n", WiFi.psk().length());

preferences.end();
    
    wasConnected = true;
    currentNetworkIndex = 0;
    connectingInProgress = false;
    
    // Re-initialize services
    if (jwtDeviceToken.length() == 0) {
      fetchDeviceToken();
    }
    if (!mqttClient.connected()) {
      connectMQTT();
    }
    
  } else {
    Serial.println("Config portal timed out");
    WiFi.mode(WIFI_STA);
    delay(100);
  }
  
  delete wm;
  inConfigMode = false;
  hotspotStarted = false;
  setupBLE();
  Serial.println("=== Returning to normal operation ===\n");
}

void checkAndReconnectWiFi() {
  if (connectingInProgress) {
    if (checkConnectionStatus()) {
      wasConnected = true;
      Serial.println("✅ Connection established!");
    }
    return;
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    if (!wasConnected) {
      Serial.printf("\n✅ WiFi Connected!\n");
      Serial.printf("SSID: %s\n", WiFi.SSID().c_str());
      Serial.printf("IP: %s\n", WiFi.localIP().toString().c_str());
      Serial.printf("RSSI: %d dBm\n", WiFi.RSSI());
      wasConnected = true;
      currentNetworkIndex = 0;
    }
    return;
  }
  
  if (wasConnected) {
    Serial.println("\n⚠️ WiFi Disconnected! Attempting to reconnect...");
    wasConnected = false;
    WiFi.disconnect(true);
    delay(500);
    currentNetworkIndex = 0;
  }
  
  if (millis() - lastReconnectAttempt > 5000) {
    lastReconnectAttempt = millis();
    
    int networkCount = getNetworkCount();
    if (networkCount == 0) {
      Serial.println("No networks configured!");
      return;
    }
    
    String ssid, password;
    if (getNetworkAtIndex(currentNetworkIndex, ssid, password)) {
      Serial.printf("\n📶 Trying network %d/%d: %s\n", 
                   currentNetworkIndex + 1, networkCount, ssid.c_str());
      connectToWiFi(ssid.c_str(), password.c_str());
      currentNetworkIndex = (currentNetworkIndex + 1) % networkCount;
    }
  }
}
//----
class AuthCB : public BLECharacteristicCallbacks {

  void onWrite(BLECharacteristic* pChar) override {

    String value = pChar->getValue();

    bool isJwt =
        (value.indexOf("eyJ") >= 0);

    bool isSetupKey =
        (value.indexOf("cofe_setup_key") >= 0);

    if (isJwt || isSetupKey) {
      Serial.println("[BLE] Auth approved ✓");
      pChar->setValue(
          "{\"type\":\"AUTH_OK\",\"message\":\"Authorized\"}");
    }
    else {
      Serial.println("[BLE] Auth rejected");
      pChar->setValue(
          "{\"type\":\"AUTH_FAIL\",\"message\":\"Invalid token\"}");
    }
  }
};

//----------
class BLEServerCB : public BLEServerCallbacks {

  void onConnect(BLEServer* pServer) override {
    bleConnected = true;
    Serial.println("[BLE] Mobile connected");

    for (int i = 0; i < SWITCH_COUNT; i++) {
      broadcastSwitchStatus(i);
    }
  }

  void onDisconnect(BLEServer* pServer) override {
    bleConnected = false;
    Serial.println("[BLE] Disconnected");

    BLEDevice::getAdvertising()->start();
  }
};
// ════════════════════════════════════════════════════════════════════════════
//  PAYLOAD ROUTERS & BROADCASTERS
// ════════════════════════════════════════════════════════════════════════════
void broadcastSwitchStatus(int switchIndex) {
  StaticJsonDocument<256> doc;
  doc["type"] = "STATUS";
  doc["device_id"] = ESP_ID;
  doc["switch_no"] = switches[switchIndex].switchNo;
  doc["state"] = switches[switchIndex].state;
  doc["source"] = switches[switchIndex].lastSource;
  doc["online"] = bleConnected || WiFi.status() == WL_CONNECTED;

  String payload;
  serializeJson(doc, payload);

  if (bleConnected && pStatusChar != nullptr) {
    pStatusChar->setValue(payload.c_str());
    pStatusChar->notify();
    Serial.printf("[TX STATUS] → BLE: %s\n", payload.c_str());
  }

  webSocket.broadcastTXT(payload);
  Serial.printf("[TX STATUS] → WS: %s\n", payload.c_str());

  if (mqttClient.connected()) {
    String topic = "home/" + ESP_ID + "/status";
    mqttClient.publish(topic.c_str(), payload.c_str());
    Serial.printf("[TX STATUS] → MQTT: %s\n", payload.c_str());
  }
}

void sendInitialStatusToClient(uint8_t num) {
  for (int i = 0; i < SWITCH_COUNT; i++) {
    StaticJsonDocument<256> doc;
    doc["type"] = "STATUS";
    doc["device_id"] = ESP_ID;
    doc["switch_no"] = switches[i].switchNo;
    doc["state"] = switches[i].state;
    doc["source"] = switches[i].lastSource;
    doc["online"] = true;

    String payload;
    serializeJson(doc, payload);
    webSocket.sendTXT(num, payload);
  }
  Serial.println("[WS] Pushed initial switch states to newly connected client.");
}

void sendDeviceInfo(const String& transport) {
  StaticJsonDocument<256> doc;
  doc["type"] = "DEVICE_INFO";
  doc["deviceId"] = ESP_ID;
  doc["switchCount"] = SWITCH_COUNT;
  doc["firmwareVersion"] = "1.0.0";
  doc["timestamp"] = 0;

  String payload;
  serializeJson(doc, payload);

  if (transport == "MQTT" && mqttClient.connected()) {
    String topic = "home/" + ESP_ID + "/info";
    mqttClient.publish(topic.c_str(), payload.c_str(), true);
  }
}

void sendTelemetryPayload(const String& transportType) {
  float mockTemp = 26.5f + ((random(-10, 11)) / 10.0f);
  float mockHumid = 55.0f + ((random(-5, 6)));

  StaticJsonDocument<256> doc;
  doc["device_id"] = ESP_ID;
  doc["temperature"] = mockTemp;
  doc["humidity"] = mockHumid;
  doc["motion"] = false;
  doc["fan"] = switches[0].state == 100 ? 1 : 0;
  doc["timestamp"] = millis();
doc["online"] = bleConnected;

  String payload;
  serializeJson(doc, payload);

  Serial.printf("[TX] → %s: %s\n", transportType.c_str(), payload.c_str());

  if (transportType == "BLE" && pTelemetryChar != nullptr) {
    pTelemetryChar->setValue(payload.c_str());
    pTelemetryChar->notify();
  } else if (transportType == "WIFI_WS") {
    webSocket.broadcastTXT(payload);
  } else if (transportType == "MQTT") {
    String topic = "home/" + ESP_ID + "/telemetry";
    mqttClient.publish(topic.c_str(), payload.c_str());
  }
}
//------

void toggleSwitchInput(int swNo, int state, String source) {

  if (swNo < 1 || swNo > SWITCH_COUNT) return;

  int index = swNo - 1;

  switches[index].state = state;
  switches[index].lastSource = source;

  digitalWrite(RELAY_PINS[index],
               state == 100 ? HIGH : LOW);

  Serial.printf(
      "[SWITCH] SW%d -> %d (%s)\n",
      swNo,
      state,
      source.c_str());

  broadcastSwitchStatus(index);
}

// ════════════════════════════════════════════════════════════════════════════
//  INBOUND COMMAND HANDLING PARSER
// ════════════════════════════════════════════════════════════════════════════
void handleIncomingCommand(String jsonStr) {
  StaticJsonDocument<512> doc;
  DeserializationError error = deserializeJson(doc, jsonStr);

  if (error) {
    Serial.println("[ERROR] Failed to parse inbound command JSON.");
    return;
  }

  const char* targetDevice = doc["device_id"];
  if (targetDevice && String(targetDevice) != ESP_ID) return;

  if (doc.containsKey("switch_no") && doc.containsKey("cmd")) {
    int swNo = doc["switch_no"];
    int cmdVal = doc["cmd"];
    const char* cmdType = doc["cmd_type"];
    String src = (cmdType != NULL) ? String(cmdType) : "APP";
    toggleSwitchInput(swNo, cmdVal, src);
  }
}

// ════════════════════════════════════════════════════════════════════════════
//  NETWORK HANDLING & SERVICE CALLBACKS
// ════════════════════════════════════════════════════════════════════════════
bool fetchDeviceToken() {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http;
  http.begin(backendTokenUrl);
  http.addHeader("Content-Type", "application/json");

  StaticJsonDocument<200> doc;
  doc["deviceId"] = ESP_ID;
  doc["deviceSecret"] = DEVICE_SECRET;

  String requestBody;
  serializeJson(doc, requestBody);

  int code = http.POST(requestBody);
  if (code == 200 || code == 201) {
    String response = http.getString();
    StaticJsonDocument<512> resDoc;
    deserializeJson(resDoc, response);
    const char* token = resDoc["token"];
    if (token) {
      jwtDeviceToken = String(token);
      Serial.println("[HTTP] Token fetched ✓");
      http.end();
      return true;
    }
  }
  http.end();
  return false;
}

bool registerLocalTransport() {
  if (WiFi.status() != WL_CONNECTED || jwtDeviceToken.length() == 0) return false;
  HTTPClient http;
  http.begin(backendRegisterLocal);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Authorization", "Bearer " + jwtDeviceToken);

  StaticJsonDocument<128> doc;
  doc["localIp"] = WiFi.localIP().toString();
  doc["localPort"] = WS_PORT;

  String body;
  serializeJson(doc, body);
  int code = http.POST(body);
  http.end();

  if (code == 200 || code == 201) {
    Serial.println("[HTTP] Local transport registered ✓");
    return true;
  }
  return false;
}

void mqttCallback(char* topic, byte* payload, unsigned long length) {
  String msg = "";
  for (unsigned long i = 0; i < length; i++) {
    msg += (char)payload[i];
  }
  Serial.printf("[MQTT RX] Target Topic [%s] -> Payload: %s\n", topic, msg.c_str());
  handleIncomingCommand(msg);
}

void connectMQTT() {
  if (jwtDeviceToken.length() == 0 && !fetchDeviceToken()) return;

  int attempts = 0;
  while (!mqttClient.connected() && attempts < 3) {
    Serial.printf("[MQTT] Connecting to broker...\n");
    if (mqttClient.connect(ESP_ID.c_str(), ESP_ID.c_str(), jwtDeviceToken.c_str())) {
      Serial.println("[MQTT] Connected & authenticated ✓");
      String commandTopic = "home/" + ESP_ID + "/command";
      mqttClient.subscribe(commandTopic.c_str(), 1);
      sendDeviceInfo("MQTT");
      return;
    } else {
      Serial.printf("[MQTT] Failed, state: %d\n", mqttClient.state());
      delay(2000);
      attempts++;
    }
  }
}

void webSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  if (type == WStype_CONNECTED) {
    Serial.printf("[WS] Client #%u connected cleanly! ✓\n", num);
    sendInitialStatusToClient(num);
  } else if (type == WStype_TEXT) {
    String msg = String((char*)payload);
    Serial.printf("[WS RX] Packet: %s\n", msg.c_str());
    handleIncomingCommand(msg);
  }
}
//---
class CommandCharCB : public BLECharacteristicCallbacks {

  void onWrite(BLECharacteristic* pChar) override {

    String value = pChar->getValue();

    Serial.println("====== BLE WRITE ======");
    Serial.print("Length=");
    Serial.println(value.length());

    Serial.print("RX=");
    Serial.println(value);

    handleIncomingCommand(value);

    Serial.println("=======================");
  }
};
//---
void initSwitchEngine() {
  for (int i = 0; i < SWITCH_COUNT; i++) {
    switches[i].switchNo = i + 1;
    switches[i].state = 0;
    switches[i].lastSource = "BOOT";

    pinMode(RELAY_PINS[i], OUTPUT);
    digitalWrite(RELAY_PINS[i], LOW);
  }
}
//---
void setupBLE() {

  BLEDevice::init(("cofe_" + ESP_ID).c_str());

  pServer = BLEDevice::createServer();
  pServer->setCallbacks(new BLEServerCB());

  BLEService* pService =
      pServer->createService(SERVICE_UUID);

  pStatusChar =
      pService->createCharacteristic(
          STATUS_CHAR_UUID,
          BLECharacteristic::PROPERTY_NOTIFY);

  pStatusChar->addDescriptor(new BLE2902());

  pTelemetryChar =
      pService->createCharacteristic(
          TELEMETRY_CHAR_UUID,
          BLECharacteristic::PROPERTY_NOTIFY);

  pTelemetryChar->addDescriptor(new BLE2902());

  BLECharacteristic* pCmdChar =
      pService->createCharacteristic(
          "beb5483e-36e1-4688-b7f5-ea07361b26a8",
          BLECharacteristic::PROPERTY_WRITE |
          BLECharacteristic::PROPERTY_WRITE_NR);

  pCmdChar->setCallbacks(new CommandCharCB());

  BLECharacteristic* pAuthChar =
      pService->createCharacteristic(
          AUTH_CHAR_UUID,
          BLECharacteristic::PROPERTY_WRITE |
          BLECharacteristic::PROPERTY_READ);

  pAuthChar->setCallbacks(new AuthCB());

  pService->start();

  BLEAdvertising* adv =
      BLEDevice::getAdvertising();

  adv->addServiceUUID(SERVICE_UUID);
  adv->setScanResponse(true);
  adv->start();

  Serial.println("[BLE] Advertising started");
}
// ════════════════════════════════════════════════════════════════════════════
//  SETUP
// ════════════════════════════════════════════════════════════════════════════
void setup() {

  Serial.begin(115200);
  delay(1000);

  pinMode(RED_LED, OUTPUT);
  pinMode(BLUE_LED, OUTPUT);
  pinMode(RESET_BUTTON, INPUT_PULLUP);

  attachInterrupt(
      digitalPinToInterrupt(RESET_BUTTON),
      resetButtonISR,
      FALLING);

  initSwitchEngine();

  backendTokenUrl =
        String(BACKEND_BASE) +
        "/auth/device-token";

    backendRegisterLocal =
        String(BACKEND_BASE) +
        "/devices/" +
        ESP_ID +
        "/register-local";

    setupBLE();

    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(false);
    WiFi.persistent(false);

    mqttClient.setServer(mqtt_server, mqtt_port);
    mqttClient.setCallback(mqttCallback);

  webSocket.begin();
  webSocket.onEvent(
      webSocketEvent);

  Serial.println("Setup complete");
}

// ════════════════════════════════════════════════════════════════════════════
//  LOOP
// ════════════════════════════════════════════════════════════════════════════
void loop() {
  // Handle hotspot start request (ONLY when button is pressed)
  if (hotspotStarted && !inConfigMode) {
    startWiFiManagerAP();
  }
  
  // Handle config mode
  if (inConfigMode) {
  ledConfigMode();
  delay(10);
  return;
}
  
  // Handle connection in progress
  if (connectingInProgress) {
    ledConnecting();
    checkConnectionStatus();
  } else {
    // Check WiFi connection and reconnect if necessary
    checkAndReconnectWiFi();
    
    // Update LED status
    if (WiFi.status() == WL_CONNECTED) {
      ledConnected();
    } else {
      ledSearching();
    }
  }
  
  // Manual button check (backup to ISR)
  static unsigned long lastButtonCheck = 0;
  if (millis() - lastButtonCheck > 200) {
    lastButtonCheck = millis();
    if (digitalRead(RESET_BUTTON) == LOW) {
      static unsigned long lastButtonPress = 0;
      if (millis() - lastButtonPress > 1000) {
        lastButtonPress = millis();
        Serial.println("\nReset button pressed (manual check)");
        hotspotStarted = true;
      }
    }
  }
  
  // Only run services if WiFi is connected
  if (WiFi.status() == WL_CONNECTED) {
    webSocket.loop();
    
    if (!localRegistered && jwtDeviceToken.length() > 0) {
      localRegistered = registerLocalTransport();
    }
    
    if (!mqttClient.connected()) {
      connectMQTT();
    }
    mqttClient.loop();

    if (millis() - lastHeartbeat >= HEARTBEAT_INTERVAL_MS) {
      lastHeartbeat = millis();
      registerLocalTransport();
    }
  }

  // Periodic Telemetry Core Loop
  if (millis() - lastTelemetrySend >= TELEMETRY_INTERVAL_MS) {
    lastTelemetrySend = millis();

   if (bleConnected) {
      sendTelemetryPayload("BLE");
    } else if (WiFi.status() == WL_CONNECTED && webSocket.connectedClients() > 0) {
      sendTelemetryPayload("WIFI_WS");
    }

    if (WiFi.status() == WL_CONNECTED && mqttClient.connected()) {
      float mockTemp = 26.5f + ((random(-10, 11)) / 10.0f);
      float mockHumid = 55.0f + ((random(-5, 6)));

      StaticJsonDocument<256> doc;
      doc["device_id"] = ESP_ID;
      doc["temperature"] = mockTemp;
      doc["humidity"] = mockHumid;
      doc["motion"] = false;
      doc["fan"] = switches[0].state == 100 ? 1 : 0;
      doc["timestamp"] = 0;

      String payload;
      serializeJson(doc, payload);
      mqttClient.publish(("home/" + ESP_ID + "/telemetry").c_str(), payload.c_str());
      Serial.printf("[TX BACKGROUND] → MQTT: %s\n", payload.c_str());
    }
  }

  // Serial Monitor Manual Overrides for testing
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim();

    if (cmd.startsWith("btn")) {
      int targetSwitch = cmd.substring(3).toInt();
      if (targetSwitch >= 1 && targetSwitch <= SWITCH_COUNT) {
        int nextState = (switches[targetSwitch - 1].state == 100) ? 0 : 100;
        toggleSwitchInput(targetSwitch, nextState, "PHYSICAL");
      }
    } else if (cmd == "killble") {
      Serial.println("[TEST] Server disconnecting all active BLE clients physically...");
      bleConnected = false;
      BLEDevice::getAdvertising()->stop();
      if (pServer != nullptr) {
        pServer->disconnect(pServer->getConnId());
      }
      Serial.println("[TEST] BLE Radio link dropped manually. Phone OS will now detect link loss! ✓");
    } else if (cmd == "status") {
      Serial.printf("[STATUS] SW1: %d | SW2: %d | SW3: %d\n",
                    switches[0].state, switches[1].state, switches[2].state);
      Serial.printf("[WIFI] Status: %s, SSID: %s, IP: %s\n",
                    WiFi.status() == WL_CONNECTED ? "Connected" : "Disconnected",
                    WiFi.SSID().c_str(),
                    WiFi.localIP().toString().c_str());
      Serial.printf("[MQTT] State: %d\n", mqttClient.state());
    } else if (cmd == "resetwifi") {
      Serial.println("Resetting WiFi credentials...");
      preferences.begin("WifiCred", false);
      preferences.clear();
      preferences.end();
      Serial.println("WiFi credentials cleared. Rebooting in 2 seconds...");
      delay(2000);
      ESP.restart();
    }
  }

  delay(10);
}