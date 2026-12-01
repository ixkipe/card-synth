#include <Arduino.h>
#include <USB.h>
#include <USBMSC.h>

USBMSC msc;

void setup() {
  Serial.begin(115200);
  Serial.println("msc probe compiled; USB.begin() not called");
}

void loop() { delay(1000); }
