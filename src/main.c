#include "header.h"
#include "main.h"

// test functions
// #define DISPLAY_TEST
// #define PWM_TEST
// #define SD_TEST
// #define I2C_TEST 
// #define RADAR_TEST
#define MAIN
// main

static uint64_t tof_start_us = 0;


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
        init_buttons();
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

            process_buttons();

            if (history_mode)
            {
                tight_loop_contents();
                continue;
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