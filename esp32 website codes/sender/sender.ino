#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <WiFiClient.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <ArduinoJson.h>
#include "UTF8_Persian_Arabic_Reshaper.h"

#include <DNSServer.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>

// -------------------------------------------------------------
// 1. HARDWARE & PINS DEFINITION
// -------------------------------------------------------------
#define BUTTON_DOWN_PIN 0
#define BUTTON_UP_PIN 15
const int mqttLedPin = 2;

#define HOLD_DURATION 1000

WiFiClient espClient;
PubSubClient client(espClient);
Preferences preferences;

DNSServer dnsServer;
AsyncWebServer server(80);
bool isCaptivePortalActive = false;

String senderId = "";
String setup_topic = "";
String delete_topic = "";

const char* mqtt_server = "broker.hivemq.com";
const int mqtt_port = 1883;

// -------------------------------------------------------------
// 2. RECEIVER MANAGEMENT
// -------------------------------------------------------------
const int MAX_RECEIVERS = 6;
const int VISIBLE_ITEMS = 4;

struct ReceiverDevice {
  String name;
  String pubTopic;
  String subTopic;
  uint8_t mac[6];
  bool state;
  bool isConfigured;
};

ReceiverDevice receivers[MAX_RECEIVERS];
int selectedIndex = 0;
int topIndex = 0;

unsigned long downPressTime = 0;
bool isDownPressed = false;
bool downHoldHandled = false;

unsigned long upPressTime = 0;
bool isUpPressed = false;
bool upHoldHandled = false;

typedef struct struct_message {
  uint8_t receiver_id;
  uint8_t state;
  uint8_t channel;
} struct_message;

struct_message myData;
uint8_t currentChannel = 1;
esp_now_peer_info_t peerInfo;

unsigned long lastMqttRetry = 0;
const unsigned long mqttRetryInterval = 5000;
unsigned long lastHeartbeat = 0;
const unsigned long heartbeatInterval = 1000;

int currentLang = -1;

U8G2_SH1106_128X64_NONAME_F_HW_I2C display(U8G2_R0, /* reset=*/U8X8_PIN_NONE);
UTF8_Persian_Arabic_Reshaper reshaper;

// -------------------------------------------------------------
// 3. CAPTIVE PORTAL HTML (Dark Theme)
// -------------------------------------------------------------
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en" dir="ltr">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>Wi-Fi Setup</title>
  <style>
    body { font-family: sans-serif; background-color: #0b0f19; color: #ffffff; margin: 0; display: flex; flex-direction: column; height: 100vh; }
    .header { display: flex; justify-content: space-between; align-items: center; padding: 20px 30px; width: 100%; box-sizing: border-box; position: absolute; top: 0; }
    .logo { color: #00d2ff; font-size: 24px; font-weight: 700; letter-spacing: 1px; }
    .lang-btn { display: inline-flex; align-items: center; gap: 6px; color: #00d2ff; font-size: 14px; background: none; border: none; cursor: pointer; font-family: inherit; }
    .form-container { margin: auto; width: 85%; max-width: 320px; text-align: center; }
    h1 { font-size: 22px; margin-bottom: 30px; font-weight: 600; }
    input { width: 100%; padding: 12px 15px; margin-bottom: 16px; background-color: rgba(255, 255, 255, 0.03); border: 1px solid rgba(255, 255, 255, 0.1); border-radius: 6px; box-sizing: border-box; font-size: 14px; color: #ffffff; outline: none; }
    input::placeholder { color: #888; }
    button.authBtn { width: 100%; padding: 12px; background-color: #00d2ff; color: #ffffff; border: none; border-radius: 6px; cursor: pointer; font-size: 15px; font-weight: 600; margin-top: 5px; }
  </style>
</head>
<body>
  <div class="header">
    <div class="logo">KAD</div>
    <button class="lang-btn" onclick="toggleLang()" dir="rtl"><span id="langText">عربي</span></button>
  </div>
  <div class="form-container">
    <h1 id="title">Wi-Fi Setup</h1>
    <form action="/save" method="POST">
      <input type="text" name="ssid" id="ssid" placeholder="Wi-Fi Name (SSID)" required>
      <input type="password" name="pass" id="pass" placeholder="Password" required>
      <button type="submit" class="authBtn" id="btn">Connect</button>
    </form>
  </div>
  <script>
    let ar = false;
    function toggleLang() {
      ar = !ar;
      document.documentElement.lang = ar ? "ar" : "en";
      document.documentElement.dir = ar ? "rtl" : "ltr";
      document.getElementById("langText").innerText = ar ? "English" : "عربي";
      document.getElementById("title").innerText = ar ? "إعداد شبكة Wi-Fi" : "Wi-Fi Setup";
      document.getElementById("ssid").placeholder = ar ? "اسم الشبكة (SSID)" : "Wi-Fi Name (SSID)";
      document.getElementById("pass").placeholder = ar ? "كلمة المرور" : "Password";
      document.getElementById("btn").innerText = ar ? "اتصال" : "Connect";
    }
  </script>
</body>
</html>
)rawliteral";

class CaptiveRequestHandler : public AsyncWebHandler {
public:
  CaptiveRequestHandler() {}
  virtual ~CaptiveRequestHandler() {}
  bool canHandle(AsyncWebServerRequest *request) { return true; }
  void handleRequest(AsyncWebServerRequest *request) { request->redirect("http://192.168.4.1/"); }
};

void parseMacAddress(const char* macStr, uint8_t* macBytes) {
  sscanf(macStr, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &macBytes[0], &macBytes[1], &macBytes[2], &macBytes[3], &macBytes[4], &macBytes[5]);
}

String getFormattedSenderId() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char idBuffer[16];
  snprintf(idBuffer, sizeof(idBuffer), "SND_%02X%02X%02X", mac[3], mac[4], mac[5]);
  return String(idBuffer);
}

void runLanguageSetup() {
  int tempLang = 0; 
  bool selected = false;

  while (!selected) {
    display.clearBuffer();
    display.setCursor(10, 15); display.print("Select Language:");
    display.setCursor(10, 32); display.print(reshaper.reshape((char*)"اختر اللغة:").c_str());
    display.setCursor(10, 48); display.print(tempLang == 0 ? "> English" : "  English");
    display.setCursor(10, 62); display.print(tempLang == 1 ? (String(">") + reshaper.reshape((char*)"عربي ")).c_str() : reshaper.reshape((char*)"عربي  ").c_str());
    display.sendBuffer();

    if (digitalRead(BUTTON_DOWN_PIN) == LOW) { tempLang = (tempLang == 0) ? 1 : 0; delay(300); }
    if (digitalRead(BUTTON_UP_PIN) == LOW) {
      currentLang = tempLang;
      preferences.putInt("lang", currentLang);
      selected = true;
      display.clearBuffer(); display.setCursor(30, 35); display.print((currentLang == 0 ? "Saved: EN" : reshaper.reshape((char*)"تم الحفظ")).c_str()); display.sendBuffer(); delay(1000);
    }
  }
}

void renderMainMenu() {
  if(isCaptivePortalActive) return;
  
  display.clearBuffer();
  int pairedCount = 0;
  for (int i = 0; i < MAX_RECEIVERS; i++) { if (receivers[i].isConfigured) pairedCount++; }

  if (pairedCount == 0) {
    display.setCursor(10, 25); display.print(senderId.c_str());
    display.setCursor(10, 45); display.print((currentLang == 0 ? "No Devices Paired" : reshaper.reshape((char*)"لا توجد أجهزة")).c_str());
    display.sendBuffer(); return;
  }

  if (!receivers[selectedIndex].isConfigured) {
    for (int i = 0; i < MAX_RECEIVERS; i++) {
      if (receivers[i].isConfigured) { selectedIndex = i; break; }
    }
  }

  int renderRow = 0;
  int currentVisibleCount = 0;

  for (int i = 0; i < MAX_RECEIVERS; i++) {
    if (!receivers[i].isConfigured) continue;
    if (currentVisibleCount >= topIndex && renderRow < VISIBLE_ITEMS) {
      int yPos = (renderRow * 16) + 14;
      display.setCursor(0, yPos); display.print(i == selectedIndex ? "> " : "  ");
      String devName = receivers[i].name;
      display.print(reshaper.reshape((char*)devName.c_str()).c_str());
      renderRow++;
    }
    currentVisibleCount++;
  }
  display.sendBuffer();
}

void showDeviceActionScreen(int idx) {
  display.clearBuffer();
  display.setCursor(0, 20);
  String devName = receivers[idx].name;
  display.print(reshaper.reshape((char*)devName.c_str()).c_str());

  display.setCursor(0, 45);
  if (currentLang == 0) {
    display.print(" State: "); display.print(receivers[idx].state ? "ON" : "OFF");
  } else {
    display.print(reshaper.reshape((char*)" الحالة: ").c_str());
    display.print(receivers[idx].state ? reshaper.reshape((char*)"تشغيل").c_str() : reshaper.reshape((char*)"إيقاف").c_str());
  }
  display.sendBuffer(); delay(1200); renderMainMenu();
}

void registerPeer(uint8_t* macAddr) {
  esp_now_del_peer(macAddr);
  memset(&peerInfo, 0, sizeof(peerInfo));
  memcpy(peerInfo.peer_addr, macAddr, 6);
  peerInfo.channel = currentChannel;
  peerInfo.encrypt = false;
  esp_now_add_peer(&peerInfo);
}

void sendEspNowToReceiver(int idx) {
  if (!receivers[idx].isConfigured) return;
  if (WiFi.status() == WL_CONNECTED) currentChannel = WiFi.channel();
  
  registerPeer(receivers[idx].mac);
  myData.receiver_id = idx; myData.state = receivers[idx].state ? 1 : 0; myData.channel = currentChannel;
  for (int i = 0; i < 3; i++) { esp_now_send(receivers[idx].mac, (uint8_t*)&myData, sizeof(myData)); delay(5); }
  
  String key = "st_" + String(idx); preferences.putBool(key.c_str(), receivers[idx].state);
}

void loadStoredReceivers() {
  preferences.begin("dev_store", false);
  for (int i = 0; i < MAX_RECEIVERS; i++) {
    String nameKey = "name_" + String(i);
    String pubKey = "pub_" + String(i); String subKey = "sub_" + String(i);
    String macKey = "mac_" + String(i); String stateKey = "st_" + String(i);

    if (preferences.isKey(nameKey.c_str())) {
      receivers[i].name = preferences.getString(nameKey.c_str(), "");
      receivers[i].pubTopic = preferences.getString(pubKey.c_str(), ""); receivers[i].subTopic = preferences.getString(subKey.c_str(), "");
      String macStr = preferences.getString(macKey.c_str(), ""); parseMacAddress(macStr.c_str(), receivers[i].mac);
      receivers[i].state = preferences.getBool(stateKey.c_str(), false); receivers[i].isConfigured = true;
    } else {
      receivers[i].isConfigured = false; receivers[i].state = false;
    }
  }
}

void saveReceiverToNVS(int idx, String name, String pub, String sub, String macStr) {
  receivers[idx].name = name; receivers[idx].pubTopic = pub; receivers[idx].subTopic = sub;
  parseMacAddress(macStr.c_str(), receivers[idx].mac); receivers[idx].isConfigured = true;

  preferences.putString(("name_" + String(idx)).c_str(), name);
  preferences.putString(("pub_" + String(idx)).c_str(), pub); preferences.putString(("sub_" + String(idx)).c_str(), sub);
  preferences.putString(("mac_" + String(idx)).c_str(), macStr);
}

void deleteReceiverFromNVS(int idx) {
  if (idx < 0 || idx >= MAX_RECEIVERS) return;
  receivers[idx].isConfigured = false; receivers[idx].state = false;
  preferences.remove(("name_" + String(idx)).c_str());
  preferences.remove(("pub_" + String(idx)).c_str()); preferences.remove(("sub_" + String(idx)).c_str());
  preferences.remove(("mac_" + String(idx)).c_str()); preferences.remove(("st_" + String(idx)).c_str());
}

void callback(char* topic, byte* payload, unsigned int length) {
  String message = ""; for (unsigned int i = 0; i < length; i++) message += (char)payload[i];
  String recvTopic = String(topic);

  if (recvTopic == setup_topic) {
    StaticJsonDocument<512> doc;
    if (!deserializeJson(doc, message)) {
      String name = doc["name"] | "New Device";
      String pub = doc["pubTopic"] | ""; String sub = doc["subTopic"] | "";
      String macStr = doc["mac"] | "FF:FF:FF:FF:FF:FF";
      int targetIdx = doc.containsKey("targetIdx") ? doc["targetIdx"].as<int>() : -1;
      
      if (targetIdx < 0 || targetIdx >= MAX_RECEIVERS) {
        for (int i = 0; i < MAX_RECEIVERS; i++) {
          if (!receivers[i].isConfigured) { targetIdx = i; break; }
        }
        if (targetIdx == -1) targetIdx = 0;
      }
      saveReceiverToNVS(targetIdx, name, pub, sub, macStr);
      if (client.connected() && pub.length() > 0) client.subscribe(pub.c_str());
      renderMainMenu();
    }
    return;
  }

  if (recvTopic == delete_topic) {
    StaticJsonDocument<128> doc;
    if (!deserializeJson(doc, message)) {
      int targetIdx = doc["index"] | -1;
      if (targetIdx >= 0 && targetIdx < MAX_RECEIVERS) { deleteReceiverFromNVS(targetIdx); renderMainMenu(); }
    }
    return;
  }

  for (int i = 0; i < MAX_RECEIVERS; i++) {
    if (receivers[i].isConfigured && receivers[i].pubTopic == recvTopic) {
      bool newState = (message == "1");
      if (receivers[i].state != newState) {
        receivers[i].state = newState; sendEspNowToReceiver(i); showDeviceActionScreen(i);
      }
      if (client.connected() && receivers[i].subTopic.length() > 0) client.publish(receivers[i].subTopic.c_str(), receivers[i].state ? "1" : "0");
      break;
    }
  }
}

void manageConnections() {
  unsigned long now = millis();
  if (WiFi.status() != WL_CONNECTED) return;

  if (!client.connected()) {
    digitalWrite(mqttLedPin, LOW);
    if (now - lastMqttRetry > mqttRetryInterval) {
      lastMqttRetry = now;
      String clientId = "ESP32Sender-" + senderId + "-" + String(random(0xffff), HEX);
      if (client.connect(clientId.c_str())) {
        digitalWrite(mqttLedPin, HIGH);
        client.subscribe(setup_topic.c_str()); client.subscribe(delete_topic.c_str());
        for (int i = 0; i < MAX_RECEIVERS; i++) {
          if (receivers[i].isConfigured) {
            if (receivers[i].pubTopic.length() > 0) client.subscribe(receivers[i].pubTopic.c_str());
            if (receivers[i].subTopic.length() > 0) client.publish(receivers[i].subTopic.c_str(), receivers[i].state ? "1" : "0");
          }
        }
      }
    }
  } else { client.loop(); }
}

void OnDataSent(const wifi_tx_info_t* tx_info, esp_now_send_status_t status) {}

void setup() {
  Serial.begin(115200);

  senderId = getFormattedSenderId();
  setup_topic = "esp32/" + senderId + "/setup/config";
  delete_topic = "esp32/" + senderId + "/setup/delete";

  pinMode(mqttLedPin, OUTPUT); digitalWrite(mqttLedPin, LOW);
  pinMode(BUTTON_DOWN_PIN, INPUT_PULLUP); pinMode(BUTTON_UP_PIN, INPUT_PULLUP);

  Wire.begin();
  display.begin(); display.enableUTF8Print(); display.setFont(u8g2_font_unifont_t_arabic);

  preferences.begin("dev_store", false);
  currentLang = preferences.getInt("lang", -1);
  if (currentLang == -1) runLanguageSetup();

  loadStoredReceivers();

  String savedSSID = preferences.getString("ssid", "");
  String savedPASS = preferences.getString("pass", "");
  
  WiFi.mode(WIFI_STA);
  if (savedSSID != "") {
    display.clearBuffer(); display.setCursor(0, 30); display.print("Connecting WiFi..."); display.sendBuffer();
    WiFi.begin(savedSSID.c_str(), savedPASS.c_str());
    
    // Try connecting for 10 seconds (20 retries * 500ms)
    int retries = 0;
    while (WiFi.status() != WL_CONNECTED && retries < 20) { 
      delay(500); 
      retries++; 
    }

    // If connection failed after 10 seconds, reboot to retry again
    if (WiFi.status() != WL_CONNECTED) {
      display.clearBuffer();
      display.setCursor(0, 25); display.print("WiFi Conn Failed!");
      display.setCursor(0, 45); display.print("Restarting...");
      display.sendBuffer();
      delay(1000);
      ESP.restart();
    }
  }

  // If no saved Wi-Fi exists, start Captive Portal AP
  if (WiFi.status() != WL_CONNECTED) {
    isCaptivePortalActive = true;
    
    display.clearBuffer();
    display.setCursor(0, 15); display.print("Connect to AP:");
    display.setCursor(0, 35); display.print("Smart Device Setup");
    display.setCursor(0, 55); display.print("To setup WiFi");
    display.sendBuffer();

    WiFi.mode(WIFI_AP);
    WiFi.softAP("Smart Device Setup");
    
    dnsServer.start(53, "*", WiFi.softAPIP());

    server.on("/", HTTP_GET, [](AsyncWebServerRequest *request){ request->send_P(200, "text/html", index_html); });
    server.on("/save", HTTP_POST, [](AsyncWebServerRequest *request){
      String newSSID; String newPASS;
      if (request->hasParam("ssid", true)) newSSID = request->getParam("ssid", true)->value();
      if (request->hasParam("pass", true)) newPASS = request->getParam("pass", true)->value();

      preferences.begin("dev_store", false);
      preferences.putString("ssid", newSSID); preferences.putString("pass", newPASS);
      
      request->send(200, "text/html", "<h2>Credentials Saved. Restarting...</h2>");
      delay(2000); ESP.restart();
    });

    server.addHandler(new CaptiveRequestHandler());
    server.begin();

    while(true) { dnsServer.processNextRequest(); delay(10); }
  }

  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(callback);

  if (esp_now_init() == ESP_OK) esp_now_register_send_cb(OnDataSent);

  renderMainMenu();
}

void loop() {
  if (isCaptivePortalActive) return;

  unsigned long now = millis();
  manageConnections();

  bool currentDownState = digitalRead(BUTTON_DOWN_PIN);
  if (currentDownState == LOW && !isDownPressed) { isDownPressed = true; downPressTime = now; downHoldHandled = false; }
  
  if (isDownPressed) {
    if (currentDownState == LOW) {
      if (!downHoldHandled && (now - downPressTime >= HOLD_DURATION)) {
        downHoldHandled = true;
        if (receivers[selectedIndex].isConfigured) {
          receivers[selectedIndex].state = !receivers[selectedIndex].state;
          sendEspNowToReceiver(selectedIndex);
          if (client.connected() && receivers[selectedIndex].subTopic.length() > 0) {
            client.publish(receivers[selectedIndex].subTopic.c_str(), receivers[selectedIndex].state ? "1" : "0");
          }
          showDeviceActionScreen(selectedIndex);
        }
      }
    } else {
      if (!downHoldHandled) {
        int nextIdx = selectedIndex; bool found = false;
        for (int i = 1; i <= MAX_RECEIVERS; i++) {
          int checkIdx = (selectedIndex + i) % MAX_RECEIVERS;
          if (receivers[checkIdx].isConfigured) { nextIdx = checkIdx; found = true; break; }
        }
        if (found) { selectedIndex = nextIdx; renderMainMenu(); }
      }
      isDownPressed = false;
    }
  }

  bool currentUpState = digitalRead(BUTTON_UP_PIN);
  if (currentUpState == LOW && !isUpPressed) { isUpPressed = true; upPressTime = now; upHoldHandled = false; }
  
  if (isUpPressed) {
    if (currentUpState == LOW) {
      if (!upHoldHandled && (now - upPressTime >= HOLD_DURATION)) {
        upHoldHandled = true;
        if (receivers[selectedIndex].isConfigured) {
          deleteReceiverFromNVS(selectedIndex);
          display.clearBuffer(); display.setCursor(15, 35); display.print((currentLang == 0 ? "DEVICE DELETED" : reshaper.reshape((char*)"تم الحذف")).c_str()); display.sendBuffer(); delay(1000);
          selectedIndex = 0; renderMainMenu();
        }
      }
    } else {
      if (!upHoldHandled) {
        int prevIdx = selectedIndex; bool found = false;
        for (int i = 1; i <= MAX_RECEIVERS; i++) {
          int checkIdx = (selectedIndex - i + MAX_RECEIVERS) % MAX_RECEIVERS;
          if (receivers[checkIdx].isConfigured) { prevIdx = checkIdx; found = true; break; }
        }
        if (found) { selectedIndex = prevIdx; renderMainMenu(); }
      }
      isUpPressed = false;
    }
  }

  if (now - lastHeartbeat >= heartbeatInterval) {
    lastHeartbeat = now;
    for (int i = 0; i < MAX_RECEIVERS; i++) { if (receivers[i].isConfigured) sendEspNowToReceiver(i); }
  }
}
