// Timing parameters
#define SERVO_SETTLE_MS 50
#define TOF_CHECK_DELAY_MS 50
#define TOF_RECHECK_MS 5
#define TOF_TIMEOUT_MS 500
#include "hardware/sync.h"

#define SERVO_STEP 5 // in degrees
#define MODE_BUTTON 21
#define HISTORY_BUTTON 26
#define DEBOUNCE_MS 150

// timer interrupt flags
static volatile bool servo_settled = false;
static volatile bool tof_check_due = false;
static volatile bool timer_error = false;

// Current servo state
static volatile int angle = -90;
static int direction = 1;

// time the current measurement started
static uint64_t tof_start_us = 0;

// irq functions
int64_t move_servo_irq(alarm_id_t id, void *data);
int64_t servo_settled_irq(alarm_id_t id, void *data);
int64_t tof_check_irq(alarm_id_t id, void *data);

// Current radar sweep
static bool sd_ready = false;
static radar_reading_t readings[MAX_MINUTE_READINGS];
static unsigned int reading_count = 0;
static uint64_t minute_start_ms = 0;

// button interrupt flags
static volatile bool mode_pressed = false;
static volatile bool history_pressed = false;

// Button debounce timestamps
static uint64_t last_mode_press_ms = 0;
static uint64_t last_history_press_ms = 0;

// radar mode
static bool history_mode = false;
static bool history_requested = false;
static int minutes_ago = 1;
static uint64_t pause_start_ms = 0;

// historical distances for LCD display
static int historical_distances[SCAN_ANGLE_COUNT];
