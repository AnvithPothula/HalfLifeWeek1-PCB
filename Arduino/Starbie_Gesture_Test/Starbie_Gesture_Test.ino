/*
  Starbie gesture test

  Checks the MPU6050 and the gesture model without the screen or the pet.
  1. Upload this to the XIAO (board: XIAO_ESP32C3).
  2. Open Tools > Serial Monitor and set it to 115200 baud.
  3. Do one gesture at a time. A new guess prints about every 2 seconds.
*/

#include <Wire.h>
#include <Starbie_Gestures_inferencing.h>

const int I2C_SDA_PIN = 7;  // XIAO D5
const int I2C_SCL_PIN = 6;  // XIAO D4
const uint8_t MPU_ADDRESS = 0x68;

const uint8_t REG_CONFIG = 0x1A;
const uint8_t REG_ACCEL_CONFIG = 0x1C;
const uint8_t REG_ACCEL_DATA = 0x3B;
const uint8_t REG_POWER = 0x6B;
const uint8_t REG_WHO_AM_I = 0x75;

const float ACCEL_LSB_PER_G = 4096.0f;  // for the +/-8 g range
const float GRAVITY_MS2 = 9.80665f;
const uint32_t I2C_SPEEDS_HZ[] = {100000, 50000, 400000};  // tried in this order
const float CONFIDENCE_NEEDED = 0.80f;  // same as Starbie.ino

// The phone that recorded the training data reports every direction with the
// opposite sign from the MPU6050, so the readings are flipped to match it.
const float SENSOR_SIGN = -1.0f;

static_assert(EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME == 3, "This test needs an accelerometer-only model.");
float samples[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE];

// False: keep the I2C bus between asking for a register and reading it (normal).
// True: release it in between, which some sensors need.
bool stopBeforeRead = false;

bool writeRegister(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(MPU_ADDRESS);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

bool readRegisters(uint8_t reg, uint8_t *buffer, uint8_t count) {
  Wire.beginTransmission(MPU_ADDRESS);
  Wire.write(reg);
  if (Wire.endTransmission(stopBeforeRead) != 0) {
    return false;
  }
  if (Wire.requestFrom(MPU_ADDRESS, count) != count) {
    return false;
  }
  for (uint8_t i = 0; i < count; i++) {
    buffer[i] = Wire.read();
  }
  return true;
}

bool sensorAnswersAddress() {
  Wire.beginTransmission(MPU_ADDRESS);
  return Wire.endTransmission() == 0;
}

// Tries each speed and read style until the ID can be read 5 times in a row.
bool findWorkingSettings(uint8_t *id) {
  bool addressSeen = false;
  for (uint32_t speed : I2C_SPEEDS_HZ) {
    Wire.setClock(speed);
    const bool seenNow = sensorAnswersAddress();
    addressSeen = addressSeen || seenNow;
    for (int style = 0; style < 2; style++) {
      stopBeforeRead = style == 1;
      int goodReads = 0;
      uint8_t firstId = 0;
      for (int i = 0; i < 5; i++) {
        uint8_t value = 0;
        if (readRegisters(REG_WHO_AM_I, &value, 1) && (i == 0 || value == firstId)) {
          firstId = value;
          goodReads++;
        }
      }
      Serial.print("  ");
      Serial.print(static_cast<int>(speed / 1000));
      Serial.print(" kHz, ");
      Serial.print(stopBeforeRead ? "separate read: " : "normal read: ");
      Serial.print(seenNow ? "address seen, " : "address not seen, ");
      Serial.print(goodReads);
      Serial.println(" of 5 reads worked");
      if (goodReads == 5) {
        *id = firstId;
        return true;
      }
    }
  }
  Serial.println(addressSeen
                     ? "SENSOR: it answers its address, but its data can't be read reliably."
                     : "SENSOR: no answer. Check the VCC, GND, SCL and SDA joints on the MPU6050.");
  return false;
}

// Prints the chip's ID, then wakes it up. Returns false if it can't be used.
bool startSensor() {
  uint8_t id = 0;
  if (!findWorkingSettings(&id)) {
    return false;
  }
  Serial.print("SENSOR: answered with ID 0x");
  Serial.print(id, HEX);
  Serial.println(id == 0x68 ? " (normal MPU6050)" : " (lookalike chip: the Adafruit library may refuse it)");

  if (!writeRegister(REG_POWER, 0x01)) {
    Serial.println("SENSOR: couldn't wake it up.");
    return false;
  }
  delay(100);
  if (!writeRegister(REG_CONFIG, 0x04) || !writeRegister(REG_ACCEL_CONFIG, 0x10)) {
    Serial.println("SENSOR: couldn't change its settings.");
    return false;
  }
  return true;
}

// Reads one sample in m/s^2 into out[0..2].
bool readSample(float *out) {
  uint8_t raw[6];
  if (!readRegisters(REG_ACCEL_DATA, raw, 6)) {
    return false;
  }
  for (int axis = 0; axis < 3; axis++) {
    const int16_t value = static_cast<int16_t>((static_cast<uint16_t>(raw[axis * 2]) << 8) | raw[axis * 2 + 1]);
    out[axis] = SENSOR_SIGN * value / ACCEL_LSB_PER_G * GRAVITY_MS2;
  }
  return true;
}

// Fills the window at the model's sample rate (about 2 seconds).
bool recordWindow() {
  const uint32_t intervalUs = static_cast<uint32_t>(EI_CLASSIFIER_INTERVAL_MS * 1000);
  uint32_t nextSampleAt = micros();
  for (size_t i = 0; i < EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE; i += 3) {
    while (static_cast<int32_t>(micros() - nextSampleAt) < 0) {
      delayMicroseconds(100);
    }
    nextSampleAt += intervalUs;
    if (!readSample(&samples[i])) {
      return false;
    }
  }
  return true;
}

void printGuess() {
  signal_t signal;
  numpy::signal_from_buffer(samples, EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE, &signal);
  ei_impulse_result_t result = {0};
  if (run_classifier(&signal, &result, false) != EI_IMPULSE_OK) {
    Serial.println("MODEL: failed to run.");
    return;
  }

  int best = 0;
  for (int i = 1; i < EI_CLASSIFIER_LABEL_COUNT; i++) {
    if (result.classification[i].value > result.classification[best].value) {
      best = i;
    }
  }
  const float confidence = result.classification[best].value;

  Serial.print(confidence > CONFIDENCE_NEEDED ? "GESTURE: " : "not sure, maybe: ");
  Serial.print(result.classification[best].label);
  Serial.print(" ");
  Serial.print(static_cast<int>(confidence * 100.0f));
  Serial.print("%   (last reading x ");
  Serial.print(samples[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 3], 1);
  Serial.print("  y ");
  Serial.print(samples[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 2], 1);
  Serial.print("  z ");
  Serial.print(samples[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE - 1], 1);
  Serial.println(")");
}

bool sensorReady = false;
int windowsUntilIdPrint = 0;

void setup() {
  Serial.begin(115200);
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
}

void loop() {
  // Repeats now and then, so the ID shows even if you open the Serial Monitor late.
  if (!sensorReady || windowsUntilIdPrint <= 0) {
    sensorReady = startSensor();
    windowsUntilIdPrint = 10;
    if (!sensorReady) {
      delay(2000);
      return;
    }
  }
  windowsUntilIdPrint--;

  if (!recordWindow()) {
    Serial.println("SENSOR: stopped answering. Check the SCL and SDA joints.");
    sensorReady = false;
    return;
  }
  printGuess();
}
