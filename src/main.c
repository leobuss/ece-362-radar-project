#include "header.h"


// Timing parameters
#define SERVO_SETTLE_MS 50
#define TOF_CHECK_DELAY_MS 50
#define TOF_RECHECK_MS 5
#define TOF_TIMEOUT_MS 500

#define SERVO_STEP 5 // in degrees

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

// test functions
// #define DISPLAY_TEST
// #define PWM_TEST
// #define SD_TEST
// #define I2C_TEST 
// #define RADAR_TEST
#define MAIN
// main

void schedule_timer(uint32_t delay_ms, alarm_callback_t callback)
{
    if (add_alarm_in_ms(delay_ms, callback, NULL, false) <= 0)
    {
        timer_error = true;
    }
}

// Move servo, then set timer for settling
int64_t move_servo_irq(alarm_id_t id, void *data)
{
    pwm_seek(angle);
    schedule_timer(SERVO_SETTLE_MS, servo_settled_irq);
    return 0;
}

// servo has settled
int64_t servo_settled_irq(alarm_id_t id, void *data)
{
    servo_settled = true;
    return 0;
}

// need a tof check
int64_t tof_check_irq(alarm_id_t id, void *data)
{
    tof_check_due = true;
    return 0;
}

static void log_measurement(int angle, int distance)
{
    if (!sd_ready)
    {
        return;
    }

    uint64_t now_ms = time_us_64() / 1000ULL;

    // check if another minute has elapsed
    if (now_ms - minute_start_ms >= MINUTE_MS)
    {
        if (reading_count > 0)
        {
            if (!scan_storage_save(readings, reading_count))
            {
                printf("SD save failed\n");
                sd_ready = false;
                return;
            }

            printf("Saved minute %d (%u readings)\n", scan_storage_count(), reading_count);
        }

        reading_count = 0;
        minute_start_ms += ((now_ms - minute_start_ms) / MINUTE_MS) * MINUTE_MS;
    }

    if (reading_count >= MAX_MINUTE_READINGS)
    {
        printf("Measurement buffer full\n");
        sd_ready = false;
        return;
    }

    readings[reading_count].angle = angle;
    readings[reading_count].distance_mm = distance;
    reading_count++;
}
// process reading and schedule next position
void process_measurement(int distance)
{
    int measured_angle = angle;

    // anything outside of threshold ignore
    if (distance != TOF_ERROR && (distance <= 0 || distance > TOF_MAX_RANGE_MM))
    {
        distance = TOF_NO_TARGET;
    }
    log_measurement(measured_angle, distance);
    radar_update(measured_angle, distance);
    radar_draw_fields(measured_angle, distance);

    if (measured_angle == 90)
    {
        direction = -1;
    }
    else if (measured_angle == -90)
    {
        direction = 1;
    }

    int next_angle = measured_angle + direction * SERVO_STEP;
    if (next_angle > 90) next_angle = 90;
    if (next_angle < -90) next_angle = -90;
    angle = next_angle;

    // scedule next servo movement
    schedule_timer(1, move_servo_irq);
}
int main(void)
{
    stdio_init_all();

    
    sleep_ms(1000);

    #ifdef MAIN

        if (!tof_init())
        {
            printf("ToF initialization failed\n");
            return 1;
        }
        lcd_init();
        pwm_start();
        radar_reset();
        radar_draw_mode(false, 0);

        sd_ready = scan_storage_init();
        if (!sd_ready)
        {
            printf("SD unavailable\n");
        }
        reading_count = 0;
        minute_start_ms = time_us_64() / 1000ULL;
        // start moving servo
        pwm_seek(-90);
        schedule_timer(500, servo_settled_irq);

        while (true)
        {
            if (timer_error)
            {
                printf("Radar alarm schedulign failed\n");
                return 1;
            }
            if (servo_settled) // servo is at final position
            {
                servo_settled = false;
                if (tof_begin_measurement() != 0)
                {
                    process_measurement(TOF_ERROR);
                }
                else
                {
                    tof_start_us = time_us_64();
                    // measurement after delay
                    schedule_timer(TOF_CHECK_DELAY_MS, tof_check_irq);
                }
            }
            if (tof_check_due)
            {
                tof_check_due = false;

                int distance = TOF_NO_TARGET;
                int status = tof_read_if_ready(&distance);

                if (status == 1) // measurement done
                {
                    process_measurement(distance);
                }
                else if (status == 0) // measurement still in progress
                {
                    if (time_us_64() - tof_start_us >= TOF_TIMEOUT_MS * 1000ULL)
                    {
                        process_measurement(TOF_ERROR);
                    }
                    else
                    {
                        schedule_timer(TOF_RECHECK_MS, tof_check_irq);
                    }
                }
                else
                {
                    process_measurement(TOF_ERROR);
                }
            }

        }
    #endif






    #ifdef DISPLAY_TEST
        display_test();
    #endif
    #ifdef PWM_TEST
        printf("calling pwm test");
        pwm_test();
    #endif
    #ifdef SD_TEST
        printf("initializing spi\n");
        fflush(stdout);
        sd_test();
    #endif
    #ifdef I2C_TEST
        i2c_test();
    #endif
    #ifdef RADAR_TEST
        printf("Starting integrated radar test \n");
        radar_test();
    #endif
    while (true){
        tight_loop_contents();
    }
    
    return 0;
}