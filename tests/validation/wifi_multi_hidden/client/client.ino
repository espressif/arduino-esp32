// Device 1 of the WiFiMulti hidden network test: a station that must try the AP again after a failed connection.
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>

WiFiMulti wifiMulti;
int connectionTests = 0;

String readLine() {
  String line;
  while (line.length() == 0) {
    if (Serial.available()) {
      line = Serial.readStringUntil('\n');
      line.trim();
    }
    delay(100);
  }
  return line;
}

// Reject the first connection only. WiFiMulti then marks the AP as failed.
bool connectionTest() {
  connectionTests++;
  bool accepted = connectionTests > 1;
  Serial.printf("[CLIENT] Connection test %d: %s\n", connectionTests, accepted ? "accepted" : "rejected");
  return accepted;
}

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(100);
  }

  Serial.println("[CLIENT] Device ready for WiFi credentials");
  Serial.println("[CLIENT] Send SSID:");
  String ssid = readLine();
  Serial.println("[CLIENT] Send Password:");
  String password = readLine();

  wifiMulti.addAP(ssid.c_str(), password.c_str());
  wifiMulti.setConnectionTestCallbackFunc(connectionTest);

  // A scan can miss the AP, so allow some more calls than needed
  for (int i = 0; i < 5 && connectionTests == 0; i++) {
    wifiMulti.run(5000, true);
  }
  if (connectionTests == 0) {
    Serial.println("[CLIENT] Hidden AP not found");
    return;
  }

  // The only known AP is marked as failed now. The next call has to clear the mark, the one after it has to connect.
  uint8_t status = WL_DISCONNECTED;
  for (int i = 0; i < 5 && status != WL_CONNECTED; i++) {
    status = wifiMulti.run(5000, true);
    Serial.printf("[CLIENT] Retry %d: status=%d\n", i + 1, status);
  }
  if (status == WL_CONNECTED) {
    Serial.printf("[CLIENT] Connected! IP=%s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("[CLIENT] Failed to connect again");
  }
}

void loop() {
  delay(1000);
}
