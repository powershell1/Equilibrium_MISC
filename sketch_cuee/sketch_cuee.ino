#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <WiFi.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <PZEM004Tv30.h>

#define PZEM_RX_PIN 16
#define PZEM_TX_PIN 17
#define PZEM_SERIAL Serial2

#define DEVICE_SERIAL "I001"
#define AUTH_KEY "bee803b2-694a-422a-bf6c-2a39d65cd4ee"

#define MQTT_BROKER "pummiphach.trueddns.com"
#define MQTT_PORT 38314
#define MQTT_CLIENT_ID "ESP32_Box1"

#define RELAY_PIN 19

#define SERVICE_UUID              "2491c78b-f009-4831-b0bf-d2c6eeef6dae"
#define WIFI_CONNECTING_CHAR_UUID "8162059c-5c7d-4b38-b0c3-439f29fed5f1"

// Global variables
BLECharacteristic *pCharacteristic = nullptr;
Preferences preferences;
WiFiClient espClient;
PubSubClient mqttClient(espClient);
PZEM004Tv30 pzem(PZEM_SERIAL, PZEM_RX_PIN, PZEM_TX_PIN);

// Used to defer WiFi connection to the main loop to avoid watchdog timeouts
String pendingSSID = "";
String pendingPass = "";
String pendingUserId = "";
bool pendingWiFiConnect = false;

void setState(bool state) {
  Serial.print("Setting outlet state to: ");
  Serial.println(state ? "ON" : "OFF");
  digitalWrite(RELAY_PIN, state ? HIGH : LOW);
}

void mqttMessageCallback(char* topic, byte* payload, unsigned int length) {
  setState((char)payload[0] == '1');
}

void connectToMQTT(String userId = "") {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Cannot connect to MQTT: WiFi not connected.");
    return;
  }
  if (!mqttClient.connected()) {
    Serial.print("Connecting to MQTT... ");
    if (mqttClient.connect(MQTT_CLIENT_ID, DEVICE_SERIAL, AUTH_KEY)) {
      Serial.println("connected to MQTT!");
      // Subscribe to outlet state updates
      String outletTopic = "outlet-state/" + String(DEVICE_SERIAL) + "/0";
      mqttClient.subscribe(outletTopic.c_str());
      Serial.print("Subscribed to: ");
      Serial.println(outletTopic);
      // Send packet
      if (userId == "") {
        Serial.println("No user ID provided, skipping change-user publish.");
        return;
      }
      String payload = "{\"userId\":\"" + userId + "\"}";
      mqttClient.publish("change-user", payload.c_str());
    } else {
      Serial.print("failed, rc=");
      Serial.println(mqttClient.state());
    }
  }
}

class MyServerCallbacks: public BLEServerCallbacks {
    void onConnect(BLEServer* pServer) {
      Serial.println("Device connected.");
    }

    void onDisconnect(BLEServer* pServer) {
      Serial.println("Device disconnected. Restarting advertising...");
      BLEDevice::startAdvertising(); // Restart advertising so it can be found again
    }
};

class WiFiCharacteristicCallbacks: public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic *pChar) {
      String value = pChar->getValue().c_str();
      if (value.length() > 0) {
        Serial.print("Received Value: ");
        Serial.println(value);
        
        // Simple comma-separated parsing "ssid,password,userId"
        int commaIndex = value.indexOf(',');
        if (commaIndex != -1) {
          String ssid = value.substring(0, commaIndex);
          String pass = value.substring(commaIndex + 1);
          int secondCommaIndex = value.indexOf(',', commaIndex + 1);
          String userId = value.substring(secondCommaIndex + 1);
          pass = value.substring(commaIndex + 1, secondCommaIndex);
          userId = value.substring(secondCommaIndex + 1);

          ssid.trim();
          pass.trim();
          userId.trim();

          pendingSSID = ssid;
          pendingPass = pass;
          pendingUserId = userId;
          pendingWiFiConnect = true;

          Serial.println("WiFi connection scheduled in main loop...");
          Serial.print("SSID: ");
          Serial.println(ssid);
          Serial.print("Password: ");
          Serial.println(pass);
        }
      }
    }
};

bool sendMeasurementData(double voltage, double current, double activePower, double activeEnergy, double frequency, double powerFactor) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Cannot send measurement: WiFi not connected.");
    return false;
  }

  if (!mqttClient.connected()) {
    connectToMQTT();
    if (!mqttClient.connected()) {
      return false;
    }
  }

  // Example measurement payload
  String payload = "{\"voltage\":" + String(voltage) + ", \"current\":" + String(current) + ", \"activePower\":" + String(activePower) + ", \"activeEnergy\":" + String(activeEnergy) + ", \"frequency\":" + String(frequency) + ", \"powerFactor\":" + String(powerFactor) + "}";
  
  if (mqttClient.publish("send-measurement", payload.c_str())) {
    Serial.println("Measurement data published: " + payload);
    return true;
  } else {
    Serial.println("Failed to publish measurement data.");
    return false;
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println("Starting BLE and WiFi work!");
  pinMode(RELAY_PIN, OUTPUT);

  // Setup MQTT server before attempting connection
  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);
  mqttClient.setCallback(mqttMessageCallback);

  // Initialize WiFi in station mode (for scanning)
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(); // Disconnect if previously connected

  // Try to connect with saved credentials
  preferences.begin("wifi", true); // true = read-only
  // Debug
  preferences.putString("userId", "A001");
  String savedSSID = preferences.getString("ssid", "");
  String savedPass = preferences.getString("password", "");
  String savedUserId = preferences.getString("userId", "");
  preferences.end();
  
  if (savedSSID.length() > 0) {
    Serial.print("Attempting to connect with saved WiFi: ");
    Serial.println(savedSSID);
    WiFi.begin(savedSSID.c_str(), savedPass.c_str());
    
    // Wait for connection with a timeout
    int retries = 0;
    while (WiFi.status() != WL_CONNECTED && retries < 30) {
      delay(500);
      Serial.print(".");
      retries++;
    }
    Serial.println();
    
    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("Connected with saved credentials!");
      connectToMQTT();
    } else {
      Serial.println("Failed to connect with saved credentials.");
    }
  }

  // Initialize device
  BLEDevice::init("SREM_Box");

  // Create server
  BLEServer *pServer = BLEDevice::createServer();
  pServer->setCallbacks(new MyServerCallbacks());
  
  // Create service
  BLEService *pService = pServer->createService(SERVICE_UUID);
  
  // Create characteristic with READ, NOTIFY and WRITE properties
  pCharacteristic = pService->createCharacteristic(
    WIFI_CONNECTING_CHAR_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY | BLECharacteristic::PROPERTY_WRITE
  );
  
  // Set the callback to handle incoming (ssid, pass)
  pCharacteristic->setCallbacks(new WiFiCharacteristicCallbacks());

  // Add descriptor for notifications
  pCharacteristic->addDescriptor(new BLE2902());

  // Set initial value
  pCharacteristic->setValue("0"); // "0" means not connected, "1" means connected
  pService->start();

  // Start advertising
  BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(SERVICE_UUID);
  pAdvertising->setScanResponse(true);
  BLEDevice::startAdvertising();
  Serial.println("BLE initialized! Scanning WiFi networks...");
}

void loop() {
  if (pendingWiFiConnect) {
    pendingWiFiConnect = false;
    
    if (mqttClient.connected()) {
      Serial.println("Disconnecting from MQTT before new WiFi setup...");
      mqttClient.disconnect();
    }

    // Disconnect from current WiFi so status check isn't accidentally skipped
    WiFi.disconnect();
    delay(100);

    Serial.print("Connecting to WiFi: ");
    Serial.println(pendingSSID);
    
    WiFi.begin(pendingSSID.c_str(), pendingPass.c_str());
    
    // Wait for connection with a timeout
    int retries = 0;
    while (WiFi.status() != WL_CONNECTED && retries < 30) { // 15 seconds timeout
      delay(500);
      Serial.print(".");
      retries++;
    }
    Serial.println();
    
    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("WiFi connected!");
      connectToMQTT(pendingUserId);
      // Save SSID and password to persistent memory
      preferences.begin("wifi", false);
      preferences.putString("ssid", pendingSSID);
      preferences.putString("password", pendingPass);
      preferences.putString("userId", pendingUserId);
      preferences.end();
      Serial.println("Credentials saved to device memory.");
      if (pCharacteristic) {
        pCharacteristic->setValue("1");
        pCharacteristic->notify();
      }
    } else {
      Serial.println("WiFi connection failed.");
      if (pCharacteristic) {
        pCharacteristic->setValue("0");
        pCharacteristic->notify();
      }
    }
  }

  if (WiFi.status() == WL_CONNECTED) {
    if (mqttClient.connected()) {
      mqttClient.loop();
    }
    
    static unsigned long lastMsg = 0;
    unsigned long now = millis();
    if (now - lastMsg > 30000) { // 30 seconds
      lastMsg = now;
      
      float voltage = pzem.voltage();
      float current = pzem.current();
      float power = pzem.power();
      float energy = pzem.energy();
      float frequency = pzem.frequency();
      float pf = pzem.pf();

      if(isnan(voltage)) voltage = 0.0;
      if(isnan(current)) current = 0.0;
      if(isnan(power)) power = 0.0;
      if(isnan(energy)) energy = 0.0;
      if(isnan(frequency)) frequency = 0.0;
      if(isnan(pf)) pf = 0.0;

      sendMeasurementData(voltage, current, power, energy, frequency, pf);
    }
  }
  
  delay(10); // Small delay to prevent watchdog issues
}