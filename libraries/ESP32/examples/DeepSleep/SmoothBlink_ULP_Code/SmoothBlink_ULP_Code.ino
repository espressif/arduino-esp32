/*
  This example smoothly blinks GPIO 2. The FSM ULP does the PWM and the fade.
  After each deep sleep the main CPU changes the fade time kept in RTC slow memory.
  ESP32, ESP32-S2, and ESP32-S3 each use their own FSM header. The branch test
  below is the one instruction those headers do not share.
*/

#include <Arduino.h>
#if CONFIG_IDF_TARGET_ESP32
#define ULP_FSM_TARGET_ESP32 1
#include "esp32/ulp.h"
#elif CONFIG_IDF_TARGET_ESP32S2
#define ULP_FSM_TARGET_ESP32S2 1
#include "esp32s2/ulp.h"
#elif CONFIG_IDF_TARGET_ESP32S3
#define ULP_FSM_TARGET_ESP32S3 1
#include "esp32s3/ulp.h"
#else
#error "SmoothBlink_ULP_Code requires the FSM ULP on ESP32, ESP32-S2, or ESP32-S3"
#endif
#include "driver/rtc_io.h"
#include "soc/rtc_io_reg.h"

// ESP32: M_BGE branches if R0 >= imm. S2/S3 ulp.h has no M_BGE; M_BG
// branches if R0 > imm, so the "R0 >= 1" test below is written as "R0 > 0" there.
#if defined(ULP_FSM_TARGET_ESP32)
#define M_BRANCH_R0_GE1(label) M_BGE(label, 1)
#else
#define M_BRANCH_R0_GE1(label) M_BG(label, 0)
#endif

// RTC Memory used for ULP internal variable and Sketch interfacing
#define RTC_dutyMeter 0
#define RTC_dir       4
#define RTC_fadeDelay 12
// *fadeCycleDelay is used to pass values to ULP and change its behavior
uint32_t *fadeCycleDelay = &RTC_SLOW_MEM[RTC_fadeDelay];
#define ULP_START_OFFSET 32

// For ESP32 Arduino, it is usually at offeset 512, defined in sdkconfig
RTC_DATA_ATTR uint32_t ULP_Started = 0;  // 0 or 1

//Time-to-Sleep
#define uS_TO_S_FACTOR 1000000ULL /* Conversion factor for micro seconds to seconds */
#define TIME_TO_SLEEP  5          /* Time ESP32 will go to sleep (in microseconds); multiplied by above conversion to achieve seconds*/

void ulp_setup() {
  if (ULP_Started) {
    return;
  }
  *fadeCycleDelay = 5;  // 5..200 works fine for a full Fade In + Out cycle
  ULP_Started = 1;

  // GPIO2 initialization (set to output and initial value is 0)
  const gpio_num_t MeterPWMPin = GPIO_NUM_2;
  rtc_gpio_init(MeterPWMPin);
  rtc_gpio_set_direction(MeterPWMPin, RTC_GPIO_MODE_OUTPUT_ONLY);
  rtc_gpio_set_level(MeterPWMPin, 0);

  // if LED is connected to GPIO2 (specify by +RTC_GPIO_OUT_DATA_S : ESP32 is 14, S2/S3 is 10)
  const uint32_t MeterPWMBit = rtc_io_number_get(MeterPWMPin) + RTC_GPIO_OUT_DATA_S;

  enum labels {
    INIFINITE_LOOP,
    RUN_PWM,
    NEXT_PWM_CYCLE,
    PWM_ON,
    PWM_OFF,
    END_PWM_CYCLE,
    POSITIVE_DIR,
    DEC_DUTY,
    INC_DUTY,
  };

  // Each comment is the C statement for that instruction.
  // Branches test R0. M_BL(label, n) is "if (R0 < n) goto label".
  // M_BRANCH_R0_GE1(label) is "if (R0 >= 1) goto label". M_BX(label) is "goto label".
  const ulp_insn_t ulp_prog[] = {
    // duty = 0; direction = 1;
    I_MOVI(R0, 0),                // R0 = 0;
    I_ST(R0, R0, RTC_dutyMeter),  // RTC_SLOW_MEM[RTC_dutyMeter] = 0;
    I_MOVI(R1, 1),                // R1 = 1;
    I_ST(R1, R0, RTC_dir),        // RTC_SLOW_MEM[RTC_dir] = 1;

    M_LABEL(INIFINITE_LOOP),  // while (1) {

    // R3 = fadeDelay; repeat the PWM burst that many times.
    I_MOVI(R3, 0),                //   R3 = 0;
    I_LD(R3, R3, RTC_fadeDelay),  //   R3 = RTC_SLOW_MEM[RTC_fadeDelay];
    M_LABEL(RUN_PWM),             //   do {

    // if (duty < 1) skip the on-time; else GPIO2 = 1 and wait duty counts.
    I_MOVI(R0, 0),                                                 //     R0 = 0;
    I_LD(R0, R0, RTC_dutyMeter),                                   //     R0 = RTC_SLOW_MEM[RTC_dutyMeter];
    M_BL(NEXT_PWM_CYCLE, 1),                                       //     if (R0 < 1) goto NEXT_PWM_CYCLE;
    I_WR_REG(RTC_GPIO_OUT_W1TS_REG, MeterPWMBit, MeterPWMBit, 1),  //     GPIO2 = 1;
    M_LABEL(PWM_ON),                                               //     do {
    M_BL(NEXT_PWM_CYCLE, 1),                                       //       if (R0 < 1) goto NEXT_PWM_CYCLE;
    //I_DELAY(8),                                                  //       // 8 is about 1 microsecond based on 8MHz
    I_SUBI(R0, R0, 1),                                             //       R0 = R0 - 1;
    M_BX(PWM_ON),                                                  //       goto PWM_ON;
    M_LABEL(NEXT_PWM_CYCLE),                                       //     // off-time = 100 - duty
    I_MOVI(R0, 0),                                                 //     R0 = 0;
    I_LD(R0, R0, RTC_dutyMeter),                                   //     R0 = RTC_SLOW_MEM[RTC_dutyMeter];
    I_MOVI(R1, 100),                                               //     R1 = 100;
    I_SUBR(R0, R1, R0),                                            //     R0 = 100 - duty;
    M_BL(END_PWM_CYCLE, 1),                                        //     if (R0 < 1) goto END_PWM_CYCLE;
    I_WR_REG(RTC_GPIO_OUT_W1TC_REG, MeterPWMBit, MeterPWMBit, 1),  //     GPIO2 = 0;
    M_LABEL(PWM_OFF),                                              //     do {
    M_BL(END_PWM_CYCLE, 1),                                        //       if (R0 < 1) goto END_PWM_CYCLE;
    //I_DELAY(8),                                                  //       // 8 is about 1us: ULP fetch+execution time
    I_SUBI(R0, R0, 1),       //       R0 = R0 - 1;
    M_BX(PWM_OFF),           //       goto PWM_OFF;
    M_LABEL(END_PWM_CYCLE),  //

    I_SUBI(R3, R3, 1),         //     R3 = R3 - 1;
    I_MOVR(R0, R3),            //     R0 = R3;
    M_BRANCH_R0_GE1(RUN_PWM),  //   } while (R3 >= 1);

    // R1 = duty; R0 = direction;
    I_MOVI(R1, 0),                //   R1 = 0;
    I_LD(R1, R1, RTC_dutyMeter),  //   R1 = RTC_SLOW_MEM[RTC_dutyMeter];
    I_MOVI(R0, 0),                //   R0 = 0;
    I_LD(R0, R0, RTC_dir),        //   R0 = RTC_SLOW_MEM[RTC_dir];

    M_BRANCH_R0_GE1(POSITIVE_DIR),  //   if (direction >= 1) goto POSITIVE_DIR;
    // direction is 0: lower the duty, or reverse when it is already 0.
    I_MOVR(R0, R1),               //     R0 = duty;
    M_BRANCH_R0_GE1(DEC_DUTY),    //     if (duty >= 1) goto DEC_DUTY;
    I_MOVI(R3, 0),                //       R3 = 0;
    I_MOVI(R2, 1),                //       R2 = 1;
    I_ST(R2, R3, RTC_dir),        //       RTC_SLOW_MEM[RTC_dir] = 1;
    M_BX(INC_DUTY),               //       goto INC_DUTY;
    M_LABEL(DEC_DUTY),            //     DEC_DUTY:
    I_SUBI(R0, R0, 2),            //     duty = duty - 2;
    I_MOVI(R2, 0),                //     R2 = 0;
    I_ST(R0, R2, RTC_dutyMeter),  //     RTC_SLOW_MEM[RTC_dutyMeter] = duty;
    M_BX(INIFINITE_LOOP),         //     goto INIFINITE_LOOP;

    M_LABEL(POSITIVE_DIR),  //   POSITIVE_DIR:  // direction is 1
    // Raise the duty, or reverse when it has reached 100.
    I_MOVR(R0, R1),               //     R0 = duty;
    M_BL(INC_DUTY, 100),          //     if (duty < 100) goto INC_DUTY;
    I_MOVI(R2, 0),                //       R2 = 0;
    I_ST(R2, R2, RTC_dir),        //       RTC_SLOW_MEM[RTC_dir] = 0;
    M_BX(DEC_DUTY),               //       goto DEC_DUTY;
    M_LABEL(INC_DUTY),            //     INC_DUTY:
    I_ADDI(R0, R0, 2),            //     duty = duty + 2;
    I_MOVI(R2, 0),                //     R2 = 0;
    I_ST(R0, R2, RTC_dutyMeter),  //     RTC_SLOW_MEM[RTC_dutyMeter] = duty;
    M_BX(INIFINITE_LOOP),         //   goto INIFINITE_LOOP;
  };
  // Run ULP program
  size_t size = sizeof(ulp_prog) / sizeof(ulp_insn_t);
  ulp_process_macros_and_load(ULP_START_OFFSET, ulp_prog, &size);
  ulp_run(ULP_START_OFFSET);
}

void setup() {
  Serial.begin(115200);

  ulp_setup();  // it really only runs on the first ESP32 boot
  Serial.printf("\nStarted smooth blink with delay %" PRIu32 "\n", *fadeCycleDelay);

  // *fadeCycleDelay resides in RTC_SLOW_MEM and persists along deep sleep waking up
  // it is used as a delay time parameter for smooth blinking, in the ULP processing code
  if (*fadeCycleDelay < 195) {
    *fadeCycleDelay += 10;
  } else {
    *fadeCycleDelay = 5;  // 5..200 works fine for a full Fade In + Out cycle
  }
  Serial.println("Entering in Deep Sleep");
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  esp_sleep_enable_timer_wakeup(TIME_TO_SLEEP * uS_TO_S_FACTOR /*/ 4*/);  // time set with variable above
  esp_deep_sleep_start();
  // From this point on, no code is executed in DEEP SLEEP mode
}

void loop() {
  // It never reaches this code because it enters in Deep Sleep mode at the end of setup()
}
