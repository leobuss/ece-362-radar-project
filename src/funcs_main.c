
#include "header.h"
#include "main.h"

// Shared variables
volatile bool servo_settled = false;
volatile bool tof_check_due = false;
volatile bool timer_error = false;

bool sd_ready = false;
unsigned int reading_count = 0;
uint64_t minute_start_ms = 0;
bool history_mode = false;

// Private servo state
static volatile int angle = -90;
static int direction = 1;

// Measurement buffer
static radar_reading_t readings[MAX_MINUTE_READINGS];

// Button interrupt flags
static volatile bool mode_pressed = false;
static volatile bool history_pressed = false;

// Debounce timestamps
static uint64_t last_mode_press_ms = 0;
static uint64_t last_history_press_ms = 0;

// History state
static bool history_requested = false;
static int minutes_ago = 1;
static uint64_t pause_start_ms = 0;
static int historical_distances[SCAN_ANGLE_COUNT];

// Forward declaration
static void show_history(void);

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

static void button_irq(uint gpio, uint32_t events)
{
    if (!(events & GPIO_IRQ_EDGE_RISE))
    {
        return;
    }

    uint64_t now_ms = time_us_64() / 1000ULL;

    if (gpio == MODE_BUTTON)
    {
        if (last_mode_press_ms == 0 ||
            now_ms - last_mode_press_ms >= DEBOUNCE_MS)
        {
            mode_pressed = true;
            last_mode_press_ms = now_ms;
        }
    }
    else if (gpio == HISTORY_BUTTON)
    {
        if (last_history_press_ms == 0 ||
            now_ms - last_history_press_ms >= DEBOUNCE_MS)
        {
            history_pressed = true;
            last_history_press_ms = now_ms;
        }
    }
}

static void enter_history(void)
{
    history_mode = true;
    history_requested = false;

    // Pause the recording clock
    pause_start_ms = time_us_64() / 1000ULL;

    // Start with the most recent saved minute
    minutes_ago = 1;

    show_history();
}

static void exit_history(void)
{
    radar_reset();
    radar_draw_mode(false, 0);

    uint64_t now_ms = time_us_64() / 1000ULL;

    // Exclude time spent in history mode
    // from the current recording minute
    minute_start_ms += now_ms - pause_start_ms;

    history_mode = false;
    history_requested = false;

    // Resume at the next servo angle
    schedule_timer(1, move_servo_irq);
}

void process_buttons(void)
{
    // Safely read and clear interrupt flags
    uint32_t interrupts = save_and_disable_interrupts();

    bool mode_event = mode_pressed;
    bool history_event = history_pressed;

    mode_pressed = false;
    history_pressed = false;

    restore_interrupts(interrupts);

    if (mode_event)
    {
        if (history_mode)
        {
            exit_history();
        }
        else
        {
            // Switch after the current measurement finishes
            history_requested = !history_requested;
        }
    }

    if (history_mode && history_event && !mode_event)
    {
        int count = scan_storage_count();

        if (count > 0)
        {
            minutes_ago++;

            // Wrap around to the newest saved minute
            if (minutes_ago > count)
            {
                minutes_ago = 1;
            }

            show_history();
        }
    }
}

void init_buttons(void)
{
    gpio_init(MODE_BUTTON);
    gpio_set_dir(MODE_BUTTON, GPIO_IN);
    gpio_pull_down(MODE_BUTTON);

    gpio_init(HISTORY_BUTTON);
    gpio_set_dir(HISTORY_BUTTON, GPIO_IN);
    gpio_pull_down(HISTORY_BUTTON);

    gpio_set_irq_enabled_with_callback(
        MODE_BUTTON,
        GPIO_IRQ_EDGE_RISE,
        true,
        button_irq
    );

    gpio_set_irq_enabled(
        HISTORY_BUTTON,
        GPIO_IRQ_EDGE_RISE,
        true
    );
}
static void show_history(void)
{
    int count = scan_storage_count();

    if (count == 0)
    {
        radar_reset();
        radar_draw_mode(true, 0);
        return;
    }

    if (scan_storage_load(minutes_ago, historical_distances))
    {
        radar_show_history(
            historical_distances,
            minutes_ago,
            count + 1 - minutes_ago,
            count
        );
    }
    else
    {
        printf("History read failed\n");

        radar_reset();
        radar_draw_mode(true, -1);
    }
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
        if (distance != TOF_ERROR &&
        (distance < RADAR_MIN_RANGE_MM ||
        distance > RADAR_MAX_RANGE_MM))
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

        if (history_requested)
    {
        enter_history();
        return;
    }
    // scedule next servo movement
    schedule_timer(1, move_servo_irq);
}