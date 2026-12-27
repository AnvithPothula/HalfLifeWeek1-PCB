/*
  Starbie: a tiny motion-controlled digital pet

  This is intentionally one file. Open this .ino file in Arduino IDE, edit
  the BEGINNER SETTINGS section, and upload it to a Seeed XIAO ESP32-C3.

  Install these libraries with Sketch > Include Library > Manage Libraries:
    - Adafruit GFX Library
    - Adafruit SSD1306
    - DHT sensor library
  Arduino IDE will offer to install their dependencies too. Click Install All.
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include <Preferences.h>
#include <math.h>
#include <Starbie_Gestures_inferencing.h>

// The model reads a window of motion samples. Each sample has
// EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME values (3 = accelerometer only,
// 6 = accelerometer + gyro), taken every EI_CLASSIFIER_INTERVAL_MS.
static_assert(EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME == 3 || EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME == 6,
              "The gesture model must use 3 (accel) or 6 (accel + gyro) values per sample.");
static_assert(EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE % EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME == 0,
              "The model window must hold a whole number of samples.");
float featureBuffer[EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE];
size_t featureIndex = 0;
bool gestureSamplingActive = false;

// =========================== BEGINNER SETTINGS ===========================
// Everything most builders will want to customize is in this one section.

// --- Your board's pins ----------------------------------------------------
// These are ESP32-C3 GPIO numbers, with the XIAO pin labels beside them.
const int I2C_SDA_PIN = 7;       // XIAO D5: OLED + MPU6050 SDA
const int I2C_SCL_PIN = 6;       // XIAO D4: OLED + MPU6050 SCL
const int DHT_PIN = 3;           // XIAO D1: DHT11 data
const int BUTTON_ONE_PIN = 4;    // XIAO D2: opens/confirms the radial menu
const int BUTTON_TWO_PIN = 5;    // XIAO D3: shows/hides stats

// Set this to false if your submission does not have a DHT11.
const bool USE_DHT11 = true;

// Most parts use these addresses. Only change them if an I2C scanner says
// your part is different (common OLED alternative: 0x3D).
const uint8_t OLED_ADDRESS = 0x3C;
const uint8_t MPU6050_ADDRESS = 0x68;

// --- Starting stats -------------------------------------------------------
// Stats are 0 to 100. They only change when you select an action or shake
// Starbie; nothing slowly drains while it sits on your desk.
const int STARTING_JOY = 70;
const int STARTING_ENERGY = 75;
const int STARTING_FULLNESS = 65;

// Set true, upload once, then set it back to false if you want a fresh pet.
const bool RESET_SAVED_PET_ON_BOOT = false;

// --- Radial menu ----------------------------------------------------------
// These four actions appear at TOP, RIGHT, BOTTOM, then LEFT in the menu.
// The last word controls the matching little visual reaction.
enum PetReaction {
  NAP_REACTION,
  JUMP_REACTION,
  HEART_REACTION,
  RUN_REACTION,
};

struct MenuItem {
  const char *label;
  int joyChange;
  int energyChange;
  int fullnessChange;
  PetReaction reaction;
};

const MenuItem MENU_ITEMS[] = {
  {"NAP",   1,  18, -4, NAP_REACTION},   // top: sleep and emit Zs
  {"PLAY", 12, -9, -5, RUN_REACTION},    // right: two fast laps + hearts
  {"FEED",  3,  2,  18, JUMP_REACTION},  // bottom: wiggle and jump
  {"PET",   7,  0,  0, HEART_REACTION},  // left: jump and emit hearts
};
const int MENU_ITEM_COUNT = sizeof(MENU_ITEMS) / sizeof(MENU_ITEMS[0]);

// --- Movement feel --------------------------------------------------------
// Bigger MENU_TILT_LIMIT makes the menu ball move less.
const float MENU_TILT_LIMIT = 6.0f;

// MPU6050 orientation: change these settings instead of rewiring your board.
// 1. If the sensor is turned 90 degrees, set SWAP_MPU_AXES to true.
// 2. If a direction feels backwards, change that direction from 1.0f to -1.0f.
const bool SWAP_MPU_AXES = false;
const float MENU_X_DIRECTION = 1.0f;
const float MENU_Y_DIRECTION = -1.0f;

// A small dead zone makes the ball rest in the center until the board is tilted.
const float MENU_CENTER_DEADZONE = 0.8f;
const float SHAKE_THRESHOLD = 7.0f;

// Shake is the only movement that has an effect outside the radial menu.
const int SHAKE_JOY_CHANGE = 5;
const int SHAKE_ENERGY_CHANGE = -2;
const int SHAKE_FULLNESS_CHANGE = -1;

// --- Your pet's bitmap and animation -------------------------------------
// This is a simplified 32 by 32, one-bit version of the supplied character.
// You can replace it with your own art later; keep these size values matched
// to the sprite array you paste in.
const int PET_SPRITE_WIDTH = 32;
const int PET_SPRITE_HEIGHT = 32;

// The pet wanders unless it is asleep. A non-nap action does a tiny shake,
// then a jump, except PLAY which runs two fast laps.
const uint16_t PET_WALK_PIXEL_MS = 70;
const uint16_t PET_PRE_JUMP_MS = 230;
const uint16_t PET_JUMP_MS = 430;
const int PET_JUMP_HEIGHT = 16;
const uint32_t NAP_DURATION_MS = 48000;  // 48 seconds: four times the old nap.
const uint16_t HEARTS_DURATION_MS = 1600;
const uint16_t PLAY_LAP_MS = 800;
const uint8_t PLAY_LAP_COUNT = 2;

// Each byte stores eight pixels, left to right. This sparse outline keeps the
// supplied creature readable on a tiny, one-bit OLED: head, eye, legs, tail,
// and a small flower-like ear accent all stay separate instead of becoming a blob.
const uint8_t PROGMEM PET_SPRITE[] = {
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x70, 0x0a, 0x00,
  0x00, 0xf8, 0x1f, 0x00,
  0x00, 0x8c, 0x3f, 0x80,
  0x00, 0x43, 0xff, 0x00,
  0x00, 0x43, 0xff, 0x00,
  0x00, 0x30, 0x7e, 0x00,
  0x00, 0x98, 0x01, 0x00,
  0x01, 0x98, 0x01, 0x80,
  0x03, 0x00, 0x10, 0xc0,
  0x03, 0x04, 0x00, 0xc0,
  0x01, 0x8b, 0x01, 0x80,
  0x01, 0xcb, 0x03, 0x80,
  0x03, 0xc0, 0x03, 0xc0,
  0x03, 0xc0, 0x03, 0xc0,
  0x01, 0xc0, 0x03, 0x80,
  0x01, 0x80, 0x01, 0x80,
  0x00, 0x60, 0x06, 0x00,
  0x00, 0x3f, 0xfc, 0x00,
  0x00, 0x7f, 0xfe, 0x00,
  0x00, 0x70, 0x0e, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
};
// ===========================================================================
// You can read below without needing to understand every line. The rest of
// the sketch handles buttons, sensors, drawing, and saving automatically.

const int SCREEN_WIDTH = 128;
const int SCREEN_HEIGHT = 64;
const int MENU_CENTER_X = 64;
const int MENU_CENTER_Y = 32;
const int MENU_ITEM_X[] = {64, 108, 64, 20};
const int MENU_ITEM_Y[] = {12, 32, 53, 32};
const int MENU_BALL_X_RANGE = 37;
const int MENU_BALL_Y_RANGE = 22;
const uint16_t BUTTON_DEBOUNCE_MS = 30;
const uint16_t MPU_READ_INTERVAL_MS = 16;
const uint16_t DHT_READ_INTERVAL_MS = 2200;
const uint16_t SHAKE_COOLDOWN_MS = 650;
const float STANDARD_GRAVITY = 9.80665f;

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
DHT dht(DHT_PIN, DHT11);
Preferences preferences;

struct PetState {
  int joy;
  int energy;
  int fullness;
};

struct ButtonState {
  int pin;
  bool stableState;
  bool lastRawState;
  uint32_t lastChangedAt;
};

enum View {
  PET_VIEW,
  MENU_VIEW,
  STATS_VIEW,
};

PetState pet = {STARTING_JOY, STARTING_ENERGY, STARTING_FULLNESS};
ButtonState buttonOne = {BUTTON_ONE_PIN, HIGH, HIGH, 0};
ButtonState buttonTwo = {BUTTON_TWO_PIN, HIGH, HIGH, 0};
View currentView = PET_VIEW;

bool mpuFound = false;
bool dhtFound = false;
float accelerationX = 0.0f;
float accelerationY = 0.0f;
float accelerationZ = STANDARD_GRAVITY;
float temperatureC = NAN;
float humidity = NAN;
float menuBallX = MENU_CENTER_X;
float menuBallY = MENU_CENTER_Y;
float menuCenterAccelerationX = 0.0f;
float menuCenterAccelerationY = 0.0f;
int selectedMenuItem = -1;
uint32_t lastMpuReadAt = 0;
uint32_t lastDhtReadAt = 0;
uint32_t lastShakeAt = 0;
uint32_t shakeAnimationEndsAt = 0;
uint32_t petJumpStartedAt = 0;
uint32_t nappingUntil = 0;
uint32_t heartAnimationEndsAt = 0;
uint32_t playRunStartedAt = 0;
int nappingPetX = 0;

int petWalkingX(uint32_t now);

int keepInRange(int value, int smallest, int largest) {
  return constrain(value, smallest, largest);
}

void changePet(int joyChange, int energyChange, int fullnessChange) {
  pet.joy = keepInRange(pet.joy + joyChange, 0, 100);
  pet.energy = keepInRange(pet.energy + energyChange, 0, 100);
  pet.fullness = keepInRange(pet.fullness + fullnessChange, 0, 100);
}

void loadPet() {
  preferences.begin("starbie", false);
  if (RESET_SAVED_PET_ON_BOOT) {
    preferences.clear();
  }
  pet.joy = preferences.getInt("joy", STARTING_JOY);
  pet.energy = preferences.getInt("energy", STARTING_ENERGY);
  pet.fullness = preferences.getInt("full", STARTING_FULLNESS);
}

void savePet() {
  preferences.putInt("joy", pet.joy);
  preferences.putInt("energy", pet.energy);
  preferences.putInt("full", pet.fullness);
}

void setUpButton(ButtonState &button) {
  pinMode(button.pin, INPUT_PULLUP);
  button.stableState = digitalRead(button.pin);
  button.lastRawState = button.stableState;
  button.lastChangedAt = millis();
}

// Returns true exactly once for each press, even if the switch bounces.
bool wasPressed(ButtonState &button) {
  const bool rawState = digitalRead(button.pin);
  const uint32_t now = millis();

  if (rawState != button.lastRawState) {
    button.lastRawState = rawState;
    button.lastChangedAt = now;
  }

  if (rawState != button.stableState &&
      now - button.lastChangedAt >= BUTTON_DEBOUNCE_MS) {
    button.stableState = rawState;
    return button.stableState == LOW;
  }

  return false;
}

void updateDht() {
  if (!dhtFound || millis() - lastDhtReadAt < DHT_READ_INTERVAL_MS) {
    return;
  }
  lastDhtReadAt = millis();

  const float newHumidity = dht.readHumidity();
  const float newTemperatureC = dht.readTemperature();
  if (!isnan(newHumidity)) {
    humidity = newHumidity;
  }
  if (!isnan(newTemperatureC)) {
    temperatureC = newTemperatureC;
  }
}

int petWalkingX(uint32_t now) {
  const int farthestX = SCREEN_WIDTH - PET_SPRITE_WIDTH;
  const uint32_t roundTrip = static_cast<uint32_t>(farthestX) * 2;
  const uint32_t step = (now / PET_WALK_PIXEL_MS) % roundTrip;
  return step <= farthestX ? step : roundTrip - step;
}

uint32_t playRunDuration() {
  return static_cast<uint32_t>(PLAY_LAP_MS) * PLAY_LAP_COUNT;
}

bool isNapping() {
  return nappingUntil != 0 && millis() < nappingUntil;
}

bool isPlaying() {
  return playRunStartedAt != 0 && millis() - playRunStartedAt < playRunDuration();
}

int playRunX(uint32_t now) {
  const int farthestX = SCREEN_WIDTH - PET_SPRITE_WIDTH;
  const uint32_t lapAge = (now - playRunStartedAt) % PLAY_LAP_MS;
  const float progress = static_cast<float>(lapAge) / PLAY_LAP_MS;
  return progress < 0.5f ? static_cast<int>(progress * 2.0f * farthestX)
                         : static_cast<int>((1.0f - progress) * 2.0f * farthestX);
}

void updatePetTimers() {
  if (nappingUntil != 0 && !isNapping()) {
    nappingUntil = 0;  // The pet wakes naturally when its nap time is over.
  }
  if (playRunStartedAt != 0 && !isPlaying()) {
    playRunStartedAt = 0;  // PLAY is exactly two left-to-right-to-left laps.
  }
}

// While the menu is open, the MPU6050 acts like a tiny air mouse. The position
// at the instant Button 1 opens the menu becomes the center for that menu use.
void updateMenuBall() {
  float xTilt = accelerationX - menuCenterAccelerationX;
  float yTilt = accelerationY - menuCenterAccelerationY;

  if (SWAP_MPU_AXES) {
    const float oldXTilt = xTilt;
    xTilt = yTilt;
    yTilt = oldXTilt;
  }
  xTilt = constrain(xTilt * MENU_X_DIRECTION, -MENU_TILT_LIMIT, MENU_TILT_LIMIT);
  yTilt = constrain(yTilt * MENU_Y_DIRECTION, -MENU_TILT_LIMIT, MENU_TILT_LIMIT);
  const float targetX = MENU_CENTER_X + (xTilt / MENU_TILT_LIMIT) * MENU_BALL_X_RANGE;
  const float targetY = MENU_CENTER_Y + (yTilt / MENU_TILT_LIMIT) * MENU_BALL_Y_RANGE;

  // This small amount of smoothing makes the ball feel less jittery.
  menuBallX += (targetX - menuBallX) * 0.20f;
  menuBallY += (targetY - menuBallY) * 0.20f;

  // The menu has four full sectors, not four tiny targets. Any tilt direction
  // past the center dead zone selects its matching top/right/bottom/left action.
  if (fabsf(xTilt) < MENU_CENTER_DEADZONE && fabsf(yTilt) < MENU_CENTER_DEADZONE) {
    selectedMenuItem = -1;
  } else if (fabsf(xTilt) > fabsf(yTilt)) {
    selectedMenuItem = xTilt > 0.0f ? 1 : 3;  // right or left
  } else {
    selectedMenuItem = yTilt > 0.0f ? 2 : 0;  // bottom or top
  }
}

// The MPU6050 stores gesture samples in its own FIFO buffer at exactly the
// model's sample rate. This keeps the timing right even though drawing the
// OLED makes each loop() much slower than one sample.
const uint8_t MPU_REG_SMPLRT_DIV = 0x19;
const uint8_t MPU_REG_CONFIG = 0x1A;
const uint8_t MPU_REG_GYRO_CONFIG = 0x1B;
const uint8_t MPU_REG_ACCEL_CONFIG = 0x1C;
const uint8_t MPU_REG_ACCEL_CONFIG_2 = 0x1D;    // only on MPU6500-type chips
const uint8_t MPU_REG_ACCEL_DATA = 0x3B;
const uint8_t MPU_REG_POWER = 0x6B;
const uint8_t MPU_REG_WHO_AM_I = 0x75;
const uint8_t MPU6050_ID = 0x68;
const uint8_t MPU_FILTER_21_HZ = 0x04;
const uint8_t MPU_REG_FIFO_EN = 0x23;
const uint8_t MPU_REG_USER_CTRL = 0x6A;
const uint8_t MPU_REG_FIFO_COUNT_H = 0x72;
const uint8_t MPU_REG_FIFO_R_W = 0x74;
const uint8_t MPU_FIFO_ACCEL_ONLY = 0x08;       // ACCEL_FIFO_EN
const uint8_t MPU_FIFO_ACCEL_AND_GYRO = 0x78;   // XG, YG, ZG and ACCEL_FIFO_EN
const uint8_t MPU_USER_CTRL_FIFO_RESET = 0x04;
const uint8_t MPU_USER_CTRL_FIFO_ENABLE = 0x40;
const uint16_t MPU_FIFO_SIZE = 512;    // MPU6500-type chips have 512 bytes, the MPU6050 has 1024
const size_t GESTURE_VALUES_PER_SAMPLE = EI_CLASSIFIER_RAW_SAMPLES_PER_FRAME;
const size_t GESTURE_BYTES_PER_SAMPLE = GESTURE_VALUES_PER_SAMPLE * 2;
const float ACCEL_LSB_PER_G = 4096.0f;   // for the +/-8 g range
const float GYRO_LSB_PER_DPS = 65.5f;    // for the +/-500 degrees per second range

// The phone that recorded the gesture training data reports acceleration with the
// opposite sign from the MPU6050, so it is flipped before it goes to the model.
const float GESTURE_ACCEL_SIGN = -1.0f;

// The model mistakes a board lying still for "pet", so windows with less movement
// than this (in m/s^2) are skipped. Real gestures in the training data are above 0.8.
const float MIN_GESTURE_MOVEMENT = 0.6f;

void writeMpuRegister(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(MPU6050_ADDRESS);
  Wire.write(reg);
  Wire.write(value);
  Wire.endTransmission();
}

// Reads byteCount bytes starting at reg. Returns false if the read failed.
bool readMpuBytes(uint8_t reg, uint8_t *buffer, size_t byteCount) {
  Wire.beginTransmission(MPU6050_ADDRESS);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) {
    return false;
  }
  const size_t received =
      Wire.requestFrom(static_cast<uint16_t>(MPU6050_ADDRESS), byteCount, true);
  if (received != byteCount) {
    return false;
  }
  for (size_t i = 0; i < byteCount; i++) {
    buffer[i] = Wire.read();
  }
  return true;
}

// Many GY-521 modules carry an MPU6500-type chip with a different ID, which the
// Adafruit MPU6050 library refuses. The registers used here work on both.
bool startMpu() {
  uint8_t id = 0;
  if (!readMpuBytes(MPU_REG_WHO_AM_I, &id, 1) || id == 0x00 || id == 0xFF) {
    return false;
  }
  Serial.print("Motion sensor ID: 0x");
  Serial.println(id, HEX);

  writeMpuRegister(MPU_REG_POWER, 0x80);  // reset
  delay(100);
  writeMpuRegister(MPU_REG_POWER, 0x01);  // wake up
  delay(100);
  writeMpuRegister(MPU_REG_CONFIG, MPU_FILTER_21_HZ);
  writeMpuRegister(MPU_REG_GYRO_CONFIG, 0x08);   // +/-500 degrees per second
  writeMpuRegister(MPU_REG_ACCEL_CONFIG, 0x10);  // +/-8 g
  if (id != MPU6050_ID) {
    writeMpuRegister(MPU_REG_ACCEL_CONFIG_2, MPU_FILTER_21_HZ);
  }

  // Read one setting back to make sure the sensor kept it.
  uint8_t accelConfig = 0;
  return readMpuBytes(MPU_REG_ACCEL_CONFIG, &accelConfig, 1) && accelConfig == 0x10;
}

void updateMpu() {
  if (!mpuFound || millis() - lastMpuReadAt < MPU_READ_INTERVAL_MS) {
    return;
  }
  lastMpuReadAt = millis();

  uint8_t raw[6];
  if (!readMpuBytes(MPU_REG_ACCEL_DATA, raw, 6)) {
    return;
  }
  float values[3];
  for (int i = 0; i < 3; i++) {
    const int16_t rawValue =
        static_cast<int16_t>((static_cast<uint16_t>(raw[i * 2]) << 8) | raw[i * 2 + 1]);
    values[i] = rawValue / ACCEL_LSB_PER_G * STANDARD_GRAVITY;
  }
  accelerationX = values[0];
  accelerationY = values[1];
  accelerationZ = values[2];
}

void resetGestureFifo() {
  writeMpuRegister(MPU_REG_USER_CTRL, MPU_USER_CTRL_FIFO_RESET);
  writeMpuRegister(MPU_REG_USER_CTRL, MPU_USER_CTRL_FIFO_ENABLE);
  featureIndex = 0;
}

// Call once after the MPU6050 ranges and filter are set.
void startGestureSampling() {
  // With the low-pass filter on, the MPU6050 samples at 1000 Hz / (1 + divider).
  const int divider =
      constrain(static_cast<int>(EI_CLASSIFIER_INTERVAL_MS + 0.5f) - 1, 0, 255);
  writeMpuRegister(MPU_REG_SMPLRT_DIV, static_cast<uint8_t>(divider));
  writeMpuRegister(MPU_REG_FIFO_EN, GESTURE_VALUES_PER_SAMPLE == 6
                                        ? MPU_FIFO_ACCEL_AND_GYRO
                                        : MPU_FIFO_ACCEL_ONLY);
  resetGestureFifo();
}

// Returns the biggest distance from the average on any acceleration axis.
float gestureMovement() {
  const size_t sampleCount = EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE / GESTURE_VALUES_PER_SAMPLE;
  float biggest = 0.0f;
  for (size_t axis = 0; axis < 3; axis++) {
    float total = 0.0f;
    for (size_t i = 0; i < sampleCount; i++) {
      total += featureBuffer[i * GESTURE_VALUES_PER_SAMPLE + axis];
    }
    const float average = total / sampleCount;
    for (size_t i = 0; i < sampleCount; i++) {
      biggest = fmaxf(biggest, fabsf(featureBuffer[i * GESTURE_VALUES_PER_SAMPLE + axis] - average));
    }
  }
  return biggest;
}

void classifyGesture() {
  const float movement = gestureMovement();
  if (movement < MIN_GESTURE_MOVEMENT) {
    Serial.println("still");
    return;
  }

  signal_t signal;
  numpy::signal_from_buffer(featureBuffer, EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE, &signal);

  ei_impulse_result_t result = {0};
  if (run_classifier(&signal, &result, false) != EI_IMPULSE_OK) {
    Serial.println("Gesture model failed to run.");
    return;
  }

  // Find the gesture with the highest confidence.
  int bestMatch = -1;
  float highestConfidence = 0.0f;
  for (uint16_t i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++) {
    if (result.classification[i].value > highestConfidence) {
      highestConfidence = result.classification[i].value;
      bestMatch = i;
    }
  }

  if (bestMatch != -1) {
    Serial.print(highestConfidence > 0.80f ? "GESTURE: " : "not sure, maybe: ");
    Serial.print(result.classification[bestMatch].label);
    Serial.print(" ");
    Serial.print(static_cast<int>(highestConfidence * 100.0f));
    Serial.print("%  movement ");
    Serial.println(movement, 1);
  }

  // Trigger the custom Starbie reactions if the model is over 80% confident.
  if (highestConfidence > 0.80f && bestMatch != -1) {
    const char *predictedGesture = result.classification[bestMatch].label;
    const uint32_t now = millis();

    if (strcmp(predictedGesture, "nap") == 0) {
      nappingPetX = petWalkingX(now);
      nappingUntil = now + NAP_DURATION_MS;
      changePet(0, 10, 0);
    } else if (strcmp(predictedGesture, "play") == 0) {
      nappingUntil = 0;
      playRunStartedAt = now;
      heartAnimationEndsAt = now + playRunDuration();
      changePet(10, -5, -5);
    } else if (strcmp(predictedGesture, "feed") == 0) {
      nappingUntil = 0;
      petJumpStartedAt = now;
      changePet(5, 0, 15);
    } else if (strcmp(predictedGesture, "pet") == 0) {
      nappingUntil = 0;
      petJumpStartedAt = now;
      heartAnimationEndsAt = now + HEARTS_DURATION_MS;
      changePet(10, 0, 0);
    }

    savePet();
  }
}

void checkForGesture() {
  if (!mpuFound || currentView != PET_VIEW) {
    gestureSamplingActive = false;
    return;
  }

  // Coming back from the menu or stats screen: drop the old samples.
  if (!gestureSamplingActive) {
    resetGestureFifo();
    gestureSamplingActive = true;
    return;
  }

  uint8_t countBytes[2];
  if (!readMpuBytes(MPU_REG_FIFO_COUNT_H, countBytes, 2)) {
    return;
  }
  uint16_t fifoCount = (static_cast<uint16_t>(countBytes[0]) << 8) | countBytes[1];

  // A full FIFO has lost samples and may be out of step, so start over.
  if (fifoCount >= MPU_FIFO_SIZE) {
    resetGestureFifo();
    return;
  }

  while (fifoCount >= GESTURE_BYTES_PER_SAMPLE) {
    uint8_t raw[12];
    if (!readMpuBytes(MPU_REG_FIFO_R_W, raw, GESTURE_BYTES_PER_SAMPLE)) {
      resetGestureFifo();
      return;
    }
    fifoCount -= GESTURE_BYTES_PER_SAMPLE;

    // FIFO order: accel X, Y, Z, then gyro X, Y, Z. Each value is 2 bytes, high byte first.
    for (size_t i = 0; i < GESTURE_VALUES_PER_SAMPLE; i++) {
      const int16_t rawValue =
          static_cast<int16_t>((static_cast<uint16_t>(raw[i * 2]) << 8) | raw[i * 2 + 1]);
      featureBuffer[featureIndex++] =
          i < 3 ? GESTURE_ACCEL_SIGN * rawValue / ACCEL_LSB_PER_G * STANDARD_GRAVITY  // m/s^2
                : rawValue / GYRO_LSB_PER_DPS * DEG_TO_RAD;          // rad/s
    }

    if (featureIndex >= EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE) {
      featureIndex = 0;
      classifyGesture();
    }
  }
}

void openMenu() {
  currentView = MENU_VIEW;
  gestureSamplingActive = false;
  selectedMenuItem = -1;
  menuBallX = MENU_CENTER_X;
  menuBallY = MENU_CENTER_Y;
  // Calibrate here so every menu starts from however the builder is holding it.
  menuCenterAccelerationX = accelerationX;
  menuCenterAccelerationY = accelerationY;
}

void chooseMenuItem() {
  if (selectedMenuItem == -1) {
    return;  // Keep the menu open until the ball reaches a choice.
  }

  const MenuItem &item = MENU_ITEMS[selectedMenuItem];
  changePet(item.joyChange, item.energyChange, item.fullnessChange);
  savePet();
  const uint32_t now = millis();
  nappingUntil = 0;
  heartAnimationEndsAt = 0;
  playRunStartedAt = 0;

  if (item.reaction == NAP_REACTION) {
    petJumpStartedAt = 0;
    nappingPetX = petWalkingX(now);
    nappingUntil = now + NAP_DURATION_MS;
  } else if (item.reaction == RUN_REACTION) {
    petJumpStartedAt = 0;
    playRunStartedAt = now;
    heartAnimationEndsAt = now + playRunDuration();
  } else {
    // A confirmed action gets a little anticipation shake before the jump.
    petJumpStartedAt = now;
    if (item.reaction == HEART_REACTION) {
      heartAnimationEndsAt = now + HEARTS_DURATION_MS;
    }
  }
  currentView = PET_VIEW;
}

void handleButtons() {
  if (wasPressed(buttonOne)) {
    if (currentView == MENU_VIEW) {
      chooseMenuItem();
    } else {
      openMenu();
    }
  }

  if (wasPressed(buttonTwo)) {
    // Button 2 never changes the pet. It only lets you peek at the values.
    currentView = currentView == STATS_VIEW ? PET_VIEW : STATS_VIEW;
  }
}

void drawSparkle(int x, int y) {
  display.drawPixel(x, y - 2, SSD1306_WHITE);
  display.drawPixel(x - 1, y - 1, SSD1306_WHITE);
  display.drawPixel(x + 1, y - 1, SSD1306_WHITE);
  display.drawPixel(x - 2, y, SSD1306_WHITE);
  display.drawPixel(x, y, SSD1306_WHITE);
  display.drawPixel(x + 2, y, SSD1306_WHITE);
  display.drawPixel(x - 1, y + 1, SSD1306_WHITE);
  display.drawPixel(x + 1, y + 1, SSD1306_WHITE);
  display.drawPixel(x, y + 2, SSD1306_WHITE);
}

void drawHeart(int x, int y) {
  // A tiny seven-pixel-wide heart that stays crisp on the OLED.
  display.fillRect(x - 2, y, 2, 2, SSD1306_WHITE);
  display.fillRect(x + 1, y, 2, 2, SSD1306_WHITE);
  display.fillRect(x - 3, y + 2, 7, 2, SSD1306_WHITE);
  display.fillRect(x - 2, y + 4, 5, 1, SSD1306_WHITE);
  display.fillRect(x - 1, y + 5, 3, 1, SSD1306_WHITE);
  display.drawPixel(x, y + 6, SSD1306_WHITE);
}

void drawHearts(uint32_t now, int petX, int petY) {
  if (now >= heartAnimationEndsAt) {
    return;
  }

  const float progress =
      1.0f - static_cast<float>(heartAnimationEndsAt - now) / HEARTS_DURATION_MS;
  const int rise = static_cast<int>(progress * 18.0f);
  drawHeart(petX + 10, petY - 3 - rise);
  drawHeart(petX + 22, petY - 9 - rise / 2);
}

void drawSleepZs(uint32_t now, int petX, int petY) {
  // The Zs float upward, then loop back down while the pet is napping.
  const int rise = static_cast<int>((now / 300UL) % 15UL);
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(petX + 23, petY - 2 - rise);
  display.print("z");
  display.setCursor(petX + 28, petY - 8 - rise / 2);
  display.print("z");
}

void drawPet() {
  display.clearDisplay();

  const uint32_t now = millis();
  int petX = isNapping() ? nappingPetX : petWalkingX(now);
  if (isPlaying()) {
    petX = playRunX(now);
  }
  int petY = SCREEN_HEIGHT - PET_SPRITE_HEIGHT;

  // The pet always wanders except during a nap; PLAY temporarily takes over.
  if (now < shakeAnimationEndsAt) {
    petX += static_cast<int>(sinf(now / 18.0f) * 3.0f);
  }

  if (!isNapping() && petJumpStartedAt != 0) {
    const uint32_t animationAge = now - petJumpStartedAt;

    if (animationAge < PET_PRE_JUMP_MS) {
      petX += static_cast<int>(sinf(now / 16.0f) * 3.0f);
    } else if (animationAge < PET_PRE_JUMP_MS + PET_JUMP_MS) {
      const float jumpProgress =
          static_cast<float>(animationAge - PET_PRE_JUMP_MS) / PET_JUMP_MS;
      petY -= static_cast<int>(sinf(jumpProgress * PI) * PET_JUMP_HEIGHT);
    } else {
      petJumpStartedAt = 0;
    }
  }

  petX = constrain(petX, 0, SCREEN_WIDTH - PET_SPRITE_WIDTH);
  display.drawBitmap(petX, petY, PET_SPRITE, PET_SPRITE_WIDTH, PET_SPRITE_HEIGHT,
                     SSD1306_WHITE);

if (!isNapping() && (now / 250) % 2 == 0) {
  drawSparkle(petX - 4, petY + 18);
}

  if (isNapping()) {
    drawSleepZs(now, petX, petY);
  }
  drawHearts(now, petX, petY);
}

void drawMenuItem(int item) {
  const int boxWidth = 33;
  const int boxHeight = 12;
  const int boxX = MENU_ITEM_X[item] - boxWidth / 2;
  const int boxY = MENU_ITEM_Y[item] - boxHeight / 2;
  const bool isSelected = item == selectedMenuItem;

  if (isSelected) {
    display.fillRoundRect(boxX, boxY, boxWidth, boxHeight, 3, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK);
  } else {
    display.drawRoundRect(boxX, boxY, boxWidth, boxHeight, 3, SSD1306_WHITE);
    display.setTextColor(SSD1306_WHITE);
  }

  display.setTextSize(1);
  const int labelLength = strlen(MENU_ITEMS[item].label);
  display.setCursor(MENU_ITEM_X[item] - labelLength * 3, MENU_ITEM_Y[item] - 3);
  display.print(MENU_ITEMS[item].label);
  display.setTextColor(SSD1306_WHITE);
}

void drawMenu() {
  display.clearDisplay();
  // The two diagonal lines divide the screen into four big selection sectors.
  display.drawLine(0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1, SSD1306_WHITE);
  display.drawLine(0, SCREEN_HEIGHT - 1, SCREEN_WIDTH - 1, 0, SSD1306_WHITE);
  for (int item = 0; item < MENU_ITEM_COUNT; item++) {
    drawMenuItem(item);
  }

  display.drawCircle(MENU_CENTER_X, MENU_CENTER_Y, 11, SSD1306_WHITE);
  display.fillCircle(static_cast<int>(menuBallX), static_cast<int>(menuBallY), 4,
                     SSD1306_WHITE);
}

void drawStatBar(int y, const char *label, int value) {
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(4, y);
  display.print(label);
  display.drawRect(48, y, 57, 8, SSD1306_WHITE);
  display.fillRect(49, y + 1, map(value, 0, 100, 0, 55), 6, SSD1306_WHITE);
  display.setCursor(109, y);
  display.print(value);
}

void drawStats() {
  display.clearDisplay();
  drawStatBar(5, "JOY", pet.joy);
  drawStatBar(20, "ENERGY", pet.energy);
  drawStatBar(35, "FULL", pet.fullness);

  display.setCursor(4, 53);
  if (!isnan(temperatureC)) {
    display.print("TEMP ");
    display.print(static_cast<int>(temperatureC));
    display.print("C");
  } else {
    display.print("TEMP --");
  }

  display.setCursor(76, 53);
  if (!isnan(humidity)) {
    display.print("H ");
    display.print(static_cast<int>(humidity));
    display.print("%");
  } else {
    display.print("H --");
  }
}

void drawCurrentView() {
  if (currentView == MENU_VIEW) {
    drawMenu();
  } else if (currentView == STATS_VIEW) {
    drawStats();
  } else {
    drawPet();
  }
  display.display();
}

void setup() {
  Serial.begin(115200);
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  setUpButton(buttonOne);
  setUpButton(buttonTwo);
  loadPet();

  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS)) {
    Serial.println("OLED not found. Check power, GND, SDA, SCL, and address.");
    while (true) {
      delay(10);
    }
  }

  mpuFound = startMpu();
  if (mpuFound) {
    startGestureSampling();
  } else {
    Serial.println("MPU6050 not found. The menu will not move until it is connected.");
  }

  if (USE_DHT11) {
    dht.begin();
    dhtFound = true;
  }

  drawCurrentView();
}

void loop() {
  updateMpu();
  updateDht();
  updatePetTimers();
  handleButtons();

  if (currentView == MENU_VIEW) {
    updateMenuBall();
  } else {
    checkForGesture();
  }

  drawCurrentView();
  delay(16);  // Smooth display updates without making the code complicated.
}