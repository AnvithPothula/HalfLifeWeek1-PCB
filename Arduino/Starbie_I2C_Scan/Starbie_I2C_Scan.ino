/*
  Starbie I2C scan

  Lists which parts answer on the SDA and SCL wires, checks those wires for shorts,
  and checks that the motion sensor has a solid power and GND connection.
  1. Upload this to the XIAO (board: XIAO_ESP32C3).
  2. Open Tools > Serial Monitor and set it to 115200 baud.
  The screen stays dark while this sketch runs. That's normal.
*/

#include <Wire.h>

const int I2C_SDA_PIN = 7;  // XIAO D5
const int I2C_SCL_PIN = 6;  // XIAO D4
const uint8_t OLED_ADDRESS = 0x3C;
const uint8_t MPU_ADDRESS = 0x68;
const uint8_t MPU_OTHER_ADDRESS = 0x69;
const uint8_t REG_ACCEL_CONFIG = 0x1C;
const uint8_t TEST_SETTING = 0x10;

bool sdaStuckLow = false;
bool sclStuckLow = false;
bool wiresBridged = false;

// Runs before Wire starts, while the 2 pins can still be read directly.
void checkForShorts() {
  pinMode(I2C_SDA_PIN, INPUT_PULLUP);
  pinMode(I2C_SCL_PIN, INPUT_PULLUP);
  delay(10);
  sdaStuckLow = digitalRead(I2C_SDA_PIN) == LOW;
  sclStuckLow = digitalRead(I2C_SCL_PIN) == LOW;

  // Pull SCL low. SDA should stay high unless the 2 wires are joined.
  if (!sdaStuckLow && !sclStuckLow) {
    pinMode(I2C_SCL_PIN, OUTPUT_OPEN_DRAIN);
    digitalWrite(I2C_SCL_PIN, LOW);
    delay(2);
    wiresBridged = digitalRead(I2C_SDA_PIN) == LOW;
    digitalWrite(I2C_SCL_PIN, HIGH);
    pinMode(I2C_SCL_PIN, INPUT_PULLUP);
    delay(2);
  }
}

bool answers(uint8_t address) {
  Wire.beginTransmission(address);
  return Wire.endTransmission() == 0;
}

// Changes a setting on the sensor, leaves the wires quiet, then checks the setting
// is still there. A sensor with no GND turns off as soon as the wires go quiet.
bool sensorKeepsPower(uint8_t address) {
  Wire.beginTransmission(address);
  Wire.write(REG_ACCEL_CONFIG);
  Wire.write(TEST_SETTING);
  if (Wire.endTransmission() != 0) {
    return false;
  }
  delay(200);
  if (!answers(address)) {
    return false;
  }
  Wire.beginTransmission(address);
  Wire.write(REG_ACCEL_CONFIG);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(address, static_cast<uint8_t>(1)) != 1) {
    return false;
  }
  return Wire.read() == TEST_SETTING;
}

void setup() {
  Serial.begin(115200);
  checkForShorts();
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
}

void loop() {
  Serial.println();
  Serial.println("--- Scan ---");
  if (sdaStuckLow) {
    Serial.println("SDA is stuck low. Look for a short from SDA to GND.");
  }
  if (sclStuckLow) {
    Serial.println("SCL is stuck low. Look for a short from SCL to GND.");
  }
  if (wiresBridged) {
    Serial.println("SDA and SCL are joined. Look for a bridge between them.");
  }

  bool foundOled = false;
  bool foundMpu = false;
  bool foundMpuOther = false;
  for (uint8_t address = 1; address < 127; address++) {
    if (!answers(address)) {
      continue;
    }
    Serial.print("Found 0x");
    Serial.println(address, HEX);
    foundOled = foundOled || address == OLED_ADDRESS;
    foundMpu = foundMpu || address == MPU_ADDRESS;
    foundMpuOther = foundMpuOther || address == MPU_OTHER_ADDRESS;
  }

  Serial.println(foundOled ? "Screen: OK" : "Screen: not found");
  if ((foundMpu || foundMpuOther) &&
      !sensorKeepsPower(foundMpu ? MPU_ADDRESS : MPU_OTHER_ADDRESS)) {
    Serial.println("Motion sensor: PROBLEM, it turns off when the wires go quiet.");
    Serial.println("Check the GND joint on the MPU6050 first (top and back), then VCC.");
  } else if (foundMpu) {
    Serial.println("Motion sensor: OK");
  } else if (foundMpuOther) {
    Serial.println("Motion sensor: OK, but it uses address 0x69 instead of 0x68");
  } else {
    Serial.println("Motion sensor: not found");
  }
  delay(3000);
}
