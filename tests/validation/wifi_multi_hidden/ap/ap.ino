// Device 0 of the WiFiMulti hidden network test: a soft AP that does not broadcast its SSID.
#include <Arduino.h>
#include <WiFi.h>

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

void setup() {
  Serial.begin(115200);
  while (!Serial) {
    delay(100);
  }

  Serial.println("[AP] Device ready for WiFi credentials");
  Serial.println("[AP] Send SSID:");
  String ssid = readLine();
  Serial.println("[AP] Send Password:");
  String password = readLine();

  WiFi.AP.begin();
  // Channel 1, hidden SSID
  if (!WiFi.AP.create(ssid, password, 1, 1)) {
    Serial.println("[AP] Failed to start AP");
    return;
  }
  Serial.printf("[AP] Started hidden SSID=%s\n", ssid.c_str());
}

void loop() {
  delay(1000);
}
