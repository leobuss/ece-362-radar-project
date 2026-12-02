#include "header.h"


// Timing parameters
#define SERVO_SETTLE_MS 20
#define TOF_CHECK_DELAY_MS 50
#define TOF_RECHECK_MS 5
#define TOF_TIMEOUT_MS 500

#define DETECTION_THRESHOLD_MM 3000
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

// ui 
#define MODE_BUTTON 21
#define HISTORY_BUTTON 26
int distances[181];

static volatile bool mode_pressed = false;
static volatile bool history_pressed = false;

// storage params
void set_fattime(int year, int month, int day, int hour, int minute, int second);
static FATFS fs;        
static FIL   logfile;   
static bool  sd_ok = false;
static int numwrites = 0;
static int scanno = 0;

// irq functions
int64_t move_servo_irq(alarm_id_t id, void *data);
int64_t servo_settled_irq(alarm_id_t id, void *data);
int64_t tof_check_irq(alarm_id_t id, void *data);
static void radar_button_irq(uint gpio, uint32_t events);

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
    add_alarm_in_ms(delay_ms, callback, NULL, false);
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

// gpio interrupt: signal which button was pressed
static void radar_button_irq(uint gpio, uint32_t events)
{
    if (events & GPIO_IRQ_EDGE_RISE)
    {
        if (gpio == MODE_BUTTON)
        {
            mode_pressed = true;
        }
        else if (gpio == HISTORY_BUTTON)
        {
            history_pressed = true;
        }
    }
}

// initialize onboard buttons and enable gpio interrupts
static void radar_init_buttons(void)
{
    // configure mode button as input
    gpio_init(MODE_BUTTON);
    gpio_set_dir(MODE_BUTTON, GPIO_IN);

    // configure history button as input
    gpio_init(HISTORY_BUTTON);
    gpio_set_dir(HISTORY_BUTTON, GPIO_IN);

    // register gpio interrupt handler for mode button
    gpio_set_irq_enabled_with_callback(
        MODE_BUTTON,
        GPIO_IRQ_EDGE_RISE,
        true,
        &radar_button_irq
    );

    // enable history button using same interrupt handler
    gpio_set_irq_enabled(
        HISTORY_BUTTON,
        GPIO_IRQ_EDGE_RISE,
        true
    );
}

//should probably be in separate file
int sd_read_last_scanno(const char *path)
{
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK)
    {
        return -1;// no file yet
    }

    FSIZE_t size  = f_size(&f);
    FSIZE_t start = (size > 128) ? size - 128 : 0;

    char buf[129];
    UINT br = 0;
    int  result = -1;

    if (f_lseek(&f, start) == FR_OK &&
        f_read(&f, buf, 128, &br) == FR_OK && br > 0)
    {
        buf[br] = '\0';
        char *end = buf + br;

        while (end > buf)
        {
            // skip trailing CR/LF
            while (end > buf && (end[-1] == '\n' || end[-1] == '\r'))
            {
                end--;
            }
            if (end == buf)
            {
                break;
            }

            // find start of line
            char *line = end;
            while (line > buf && line[-1] != '\n')
            {
                line--;
            }

            // handle file cutoff
            if (line == buf && start > 0)
            {
                break;
            }

            *end = '\0';
            int a, d, s;
            if (sscanf(line, "%d,%d,%d", &a, &d, &s) == 3)
            {
                result = s;
                break;
            }
            end = line; // handle bad line
        }
    }

    f_close(&f);
    return result;
}


// reads scan data into vector
// pretty sure this will lose lines. probably not too bog of a problem
static void sd_read_data(const char *path, int des_scanno)
{
    // clear array
    for(int i = 0; i <= 180; i++){
        distances[i] = -1;
    }
    
    int cur_s = scanno;

    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK)
    {
        return -1;// no file yet
    }

    FSIZE_t size  = f_size(&f);
    FSIZE_t start = (size > 4096) ? size - 4096 : 0; //probably too big

    char buf[4097];
    UINT br = 0;

    while (cur_s >= des_scanno){
        if (f_lseek(&f, start) == FR_OK &&
            f_read(&f, buf, 4096, &br) == FR_OK && br > 0)
        {
            buf[br] = '\0';
            char *end = buf + br;

            while (end > buf)
            {
                // skip trailing CR/LF
                while (end > buf && (end[-1] == '\n' || end[-1] == '\r'))
                {
                    end--;
                }
                if (end == buf)
                {
                    break;
                }

                // find start of line
                char *line = end;
                while (line > buf && line[-1] != '\n')
                {
                    line--;
                }

                // handle file cutoff
                if (line == buf && start > 0)
                {
                    break;
                }

                *end = '\0';
                int a, d, s; //angle, distance, scanno
                if (sscanf(line, "%d,%d,%d", &a, &d, &s) == 3)
                {
                    if(s < cur_s)
                    {
                        cur_s = s;
                    }
                    if(s == des_scanno)
                    {
                        distances[a + 90] = d;
                    }
                    if(s < des_scanno)
                    {
                        break; //kick out if prior scan is reached
                    }
                }
                end = line; // handle bad line / advance to next
            }
        }

        if(start == 0)
        {
            break;
        }
        
        start = (start > 4096) ? start - 4096 : 0;
    }

    f_close(&f);
    return;
}

// set up sd card log
static bool sd_log_open(void)
{
    // set timestamps
    set_fattime(2026, 12, 1, 19, 43, 0); //time for file timestamp

    FRESULT fr = f_mount(&fs, "", 1);
    if (fr != FR_OK) 
    {
        printf("mount failed: %d\n", fr); 
        return false; 
    }

    //read last saved scan number
    scanno = sd_read_last_scanno("SCANLOG.TXT") + 1;

    // open or create log file, seek to end
    fr = f_open(&logfile, "SCANLOG.TXT", FA_WRITE | FA_OPEN_APPEND);
    if (fr != FR_OK) 
    {
        printf("open failed: %d\n", fr); 
        return false; 
    }

    //f_printf(&logfile, "angle,distance_mm,scanno\n"); //column labels. Need to only place header at beginning of file.
    f_sync(&logfile); //confirm write
    return true;
}

// process reading and schedule next position
void process_measurement(int distance)
{
    int measured_angle = angle;

    bool detected = distance > 0 && distance <= DETECTION_THRESHOLD_MM;

    // anything outside of threshold ignore
    int display_distance = distance;
    if (distance > DETECTION_THRESHOLD_MM)
    {
        display_distance = TOF_NO_TARGET;
    }

    if (detected && sd_ok)
    {
        f_printf(&logfile, "%d,%d,%d\n", measured_angle, distance, scanno);
        if (++numwrites % 10 == 0) 
        {
            f_sync(&logfile);   // flush every 10 records

        }
    }
    else if (detected)
    {
        //output to serial if SD is broken
        printf("detected object at %d degrees and %dm", angle, distance);
    }

    // go to next angle
    int next_angle = angle + direction * SERVO_STEP;

    if (next_angle > 90 || next_angle < -90)
    {
        direction = -direction;
        next_angle = angle + direction * SERVO_STEP;
        scanno++;
    }

    angle = next_angle;

    // state next servo movement
    schedule_timer(1, move_servo_irq);

    // update display
    radar_update(measured_angle, display_distance);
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
        radar_init_buttons();
        pwm_start();
        sd_ok = sd_log_open();
        radar_draw_background();
        radar_draw_mode(false, 0);

        // start in live scan mode
        bool history_mode = false;
        int history_index = 0;

        // start moving servo
        pwm_seek(-90);
        schedule_timer(300, servo_settled_irq);

        while (true)
        {
            uint32_t interrupts = save_and_disable_interrupts();
            bool mode_event = mode_pressed;
            bool history_event = history_pressed;
            mode_pressed = false;
            history_pressed = false;
            restore_interrupts(interrupts);

            // toggle between live scan and scan history
            if (mode_event)
            {
                history_mode = !history_mode;

                if (history_mode)
                {
                    history_index = 0;
                    // open newest historical scan
                    // effectively a hold
                    sd_read_data("SCANLOG.TXT", scanno);

                    radar_show_history(
                    distances,
                    0, //placeholder for minutes. possibly remove functionality.
                    scanno,
                    scanno);
                }
                else
                {
                    // clear history and resume live scan
                    radar_reset();
                    radar_draw_mode(false, 0);

                }
            }

            // cycle through historical scans
            if (history_mode && history_event && !mode_event)
            {
                history_index++;

                // wrap around to newest scan
                if (history_index >= scanno)
                {
                    history_index = 0;
                }

                sd_read_data("SCANLOG.TXT", scanno - history_index);

                radar_show_history(
                    distances,
                    0, //placeholder for minutes. possibly remove functionality.
                    scanno - history_index,
                    scanno);
            }

            if (!history_mode)
            {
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