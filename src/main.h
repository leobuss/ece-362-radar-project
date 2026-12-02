// Timing parameters
#define SERVO_SETTLE_MS 50
#define TOF_CHECK_DELAY_MS 100
#define TOF_RECHECK_MS 5
#define TOF_TIMEOUT_MS 500
#include "hardware/sync.h"

#define SERVO_STEP 5 // in degrees
#define MODE_BUTTON 21
#define HISTORY_BUTTON 26
#define DEBOUNCE_MS 150

extern volatile bool servo_settled;
extern volatile bool tof_check_due;
extern volatile bool timer_error;

extern bool sd_ready;
extern unsigned int reading_count;
extern uint64_t minute_start_ms;
extern bool history_mode;

// Timer interrupt functions
int64_t move_servo_irq(alarm_id_t id, void *data);
int64_t servo_settled_irq(alarm_id_t id, void *data);
int64_t tof_check_irq(alarm_id_t id, void *data);

// Main application functions
void schedule_timer(uint32_t delay_ms, alarm_callback_t callback);
void init_buttons(void);
void process_buttons(void);
void process_measurement(int distance);