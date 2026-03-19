#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <WiFi.h>
#include <Preferences.h>
#include <PubSubClient.h>

#define MQTT_BROKER "pummiphach.trueddns.com"
#define MQTT_PORT 38314
#define MQTT_CLIENT_ID "ESP32_Box1"
#define MQTT_AUTH_KEY "b29c21ee-b927-4aed-be57-5d20e4b9b42a"

// Generate unique UUIDs: https://www.uuidgenerator.net/
#define SERVICE_UUID              "2491c78b-f009-4831-b0bf-d2c6eeef6dae"
#define WIFI_CONNECTING_CHAR_UUID "8162059c-5c7d-4b38-b0c3-439f29fed5f1"

// Global variables
BLECharacteristic *pCharacteristic = nullptr;
Preferences preferences;
WiFiClient espClient;
PubSubClient mqttClient(espClient);

// Used to defer WiFi connection to the main loop to avoid watchdog timeouts
String pendingSSID = "";
String pendingPass = "";
bool pendingWiFiConnect = false;

void connectToMQTT() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Cannot connect to MQTT: WiFi not connected.");
    return;
  }
  if (!mqttClient.connected()) {
    Serial.print("Connecting to MQTT... ");
    if (mqttClient.connect(MQTT_CLIENT_ID, "esp32", MQTT_AUTH_KEY)) {
      Serial.println("connected to MQTT!");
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
        
        // Simple comma-separated parsing "ssid,password"
        int commaIndex = value.indexOf(',');
        if (commaIndex != -1) {
          String ssid = value.substring(0, commaIndex);
          String pass = value.substring(commaIndex + 1);
          ssid.trim();
          pass.trim();
          
          pendingSSID = ssid;
          pendingPass = pass;
          pendingWiFiConnect = true;

          Serial.println("WiFi connection scheduled in main loop...");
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

  // Setup MQTT server before attempting connection
  mqttClient.setServer(MQTT_BROKER, MQTT_PORT);

  // Initialize WiFi in station mode (for scanning)
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(); // Disconnect if previously connected

  // Try to connect with saved credentials
  preferences.begin("wifi", true); // true = read-only
  String savedSSID = preferences.getString("ssid", "");
  String savedPass = preferences.getString("password", "");
  preferences.end();
  
  if (savedSSID.length() > 0) {
    Serial.print("Attempting to connect with saved WiFi: ");
    Serial.println(savedSSID);
    WiFi.begin(savedSSID.c_str(), savedPass.c_str());
    
    // Wait for connection with a timeout
    int retries = 0;
    while (WiFi.status() != WL_CONNECTED && retries < 10) {
      delay(500);
      retries++;
    }
    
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
    while (WiFi.status() != WL_CONNECTED && retries < 10) { // 5 seconds timeout
      delay(500);
      retries++;
    }
    
    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("WiFi connected!");
      connectToMQTT();
      // Save SSID and password to persistent memory
      preferences.begin("wifi", false);
      preferences.putString("ssid", pendingSSID);
      preferences.putString("password", pendingPass);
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
    
    // Example: send measurement every 5 seconds
    static unsigned long lastMsg = 0;
    unsigned long now = millis();
    if (now - lastMsg > 5000) {
      lastMsg = now;
      // Provide dummy data to match the function signature
      sendMeasurementData(220.0, 1.5, 330.0, 12.5, 50.0, 0.95);
    }
  }
  
  delay(10); // Small delay to prevent watchdog issues
}