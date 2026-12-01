#include "header.h"

#define SCAN_FILE "0:/SCANS.CSV"
#define CSV_HEADER "minute_id,angle_deg,distance_mm\n"

static FATFS scan_filesystem;
static bool storage_mounted = false;
static int highest_minute = 0;


void set_fattime(int year, int month, int day, int hour, int minute, int second);

static bool write_string(FIL *file, const char *str)
{
    UINT written = 0;
    UINT length = strlen(str);
    return f_write(file, str, length, &written) == FR_OK && written == length;
}

static bool parse_reading(const char *line,int *minute,int *angle, int *distance)
{
    char extra;
    return strchr(line, '\n') != NULL &&
           sscanf(line, "%d,%d,%d %c", minute, angle, distance, &extra) == 3 && *minute > 0 && *angle >= -90 && *angle <= 90 &&
            (*distance == TOF_ERROR || *distance == TOF_NO_TARGET || (*distance > 0 && *distance <= TOF_MAX_RANGE_MM));
}

bool scan_storage_init(void)
{
    storage_mounted = false;
    highest_minute = 0;

    set_fattime(1980, 1, 1, 0, 0, 0);

    FRESULT result = f_mount(&scan_filesystem, "0:", 1);

    if (result != FR_OK)
    {
        printf("SD mount failed: %d\n", result);
        return false;
    }

    FIL file;
    result = f_open(&file, SCAN_FILE, FA_READ | FA_WRITE | FA_OPEN_ALWAYS);

    if (result != FR_OK)
    {
        printf("CSV open failed\n");
        return false;
    }

    bool ok = true;

    // If no CSV exists, create the header
    if (f_size(&file) == 0)
    {
        ok = write_string(&file, CSV_HEADER);
    }
    else
    {
        char line[64];

        // Read and verify the CSV header
        ok = f_gets(line, sizeof(line), &file) != NULL && strcmp(line, CSV_HEADER) == 0;

        // Read existing measurements
        while (ok && f_tell(&file) < f_size(&file))
        {
            int minute;
            int angle;
            int distance;

            if (f_gets(line, sizeof(line), &file) == NULL || !parse_reading(line, &minute, &angle, &distance))
            {
                ok = false;
                break;
            }

            if (minute > highest_minute)
            {
                highest_minute = minute;
            }
        }
    }

    if (f_close(&file) != FR_OK)
    {
        ok = false;
    }

    if (!ok)
    {
        printf("Invalid CSV file\n");
        highest_minute = 0;
        return false;
    }

    storage_mounted = true;

    printf("SD initialized: %d saved minutes\n", highest_minute);

    return true;
}

bool scan_storage_save(const radar_reading_t *readings, unsigned int count)
{
    if (!storage_mounted ||
        count == 0 ||
        count > MAX_MINUTE_READINGS)
    {
        return false;
    }

    FIL file;

    FRESULT result = f_open(&file, SCAN_FILE, FA_WRITE | FA_OPEN_APPEND);

    if (result != FR_OK)
    {
        return false;
    }

    int minute_id = highest_minute + 1;
    bool ok = true;

    for (unsigned int i = 0; i < count && ok; i++)
    {
        char line[64];

        int length = snprintf(line, sizeof(line), "%d,%d,%d\n", minute_id, readings[i].angle, readings[i].distance_mm);

        if (length <= 0 || (size_t)length >= sizeof(line))
        {
            ok = false;
            break;
        }

        ok = write_string(&file, line);
    }

    if (f_close(&file) != FR_OK)
    {
        ok = false;
    }

    if (ok)
    {
        highest_minute++;
    }

    return ok;
}

int scan_storage_count(void)
{
    return highest_minute;
}

bool scan_storage_load(int minutes_ago, int distances[SCAN_ANGLE_COUNT])
{
    if (!storage_mounted ||
        minutes_ago < 1 ||
        minutes_ago > highest_minute)
    {
        return false;
    }

    int target_minute = highest_minute + 1 - minutes_ago;

    // Clear historical radar data
    for (int i = 0; i < SCAN_ANGLE_COUNT; i++)
    {
        distances[i] = SCAN_UNMEASURED;
    }

    FIL file;

    if (f_open(&file, SCAN_FILE, FA_READ) != FR_OK)
    {
        return false;
    }

    char line[64];
    bool found = false;

    // Skip CSV header
    bool ok = f_gets(line, sizeof(line), &file) != NULL;

    while (ok && f_tell(&file) < f_size(&file))
    {
        int minute;
        int angle;
        int distance;

        if (f_gets(line, sizeof(line), &file) == NULL || !parse_reading(line, &minute, &angle, &distance))
        {
            ok = false;
            break;
        }

        // Skip earlier minutes
        if (minute < target_minute)
        {
            continue;
        }

        // Stop once we pass the requested minute
        if (minute > target_minute)
        {
            break;
        }

        // Most recent reading at each angle is retained
        distances[angle + 90] = distance;
        found = true;
    }

    if (f_close(&file) != FR_OK)
    {
        ok = false;
    }

    return ok && found;
}