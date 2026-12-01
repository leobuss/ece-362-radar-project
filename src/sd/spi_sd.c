#include "header.h"

// NOTE: GPIO 28-31 only exist on RP2350B packages. On those parts
// SPI1 RX=28, SCK=30, TX=31 are valid SPI1 pins. CS is driven as plain GPIO.
#define SD_MOSI 31
#define SD_MISO 28
#define SD_SCK  30
#define SD_CSn  29

// The SD spec requires 100-400 kHz until the card leaves idle state.
#define SD_INIT_BAUD 200000
// Clock used after initialization. Keep this low (1-4 MHz) on a breadboard;
// raise it once the wiring is on a PCB.
#define SD_RUN_BAUD  4000000

// provided by uart.c
void init_uart(void);
void init_uart_irq(void);
void command_shell(void);

struct reading
{
    float angle;
    float distance;
    uint32_t time;
};

static bool sd_spi_ready = false;

// Deassert CS, then send one extra byte of clocks with CS high.
// This lets the card finish its last operation and release MISO.
// MOSI stays under SPI control: the extra byte is 0xFF so MOSI is high.
void disable_sdcard(void)
{
    gpio_put(SD_CSn, 1);
    sdcard_write(0xFF);
}

// Assert CS, then send one dummy byte so the card sees clocks with CS low
// before the first command byte.
void enable_sdcard(void)
{
    gpio_put(SD_CSn, 0);
    sdcard_write(0xFF);
}

// Hardware setup. Safe to call repeatedly.
// The SPI block is fully re-initialized every time (reset, slow clock, mode 0),
// exactly as the original driver did. Earlier versions only changed the baud
// rate on later calls, which left the block in a different state from the
// first call; that is the main difference between the raw test (works) and
// disk_initialize() (did not).
void init_spi_sdcard(void)
{
    // Chip select, once: gpio_init muxes the pin to SIO. Latch the high
    // level *before* enabling the output so CS never glitches low.
    if (!sd_spi_ready)
    {
        gpio_init(SD_CSn);
        gpio_put(SD_CSn, 1);
        gpio_set_dir(SD_CSn, GPIO_OUT);
        sd_spi_ready = true;
    }

    spi_init(spi1, SD_INIT_BAUD);
    spi_set_format(spi1, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);

    gpio_set_function(SD_MOSI, GPIO_FUNC_SPI);
    gpio_set_function(SD_MISO, GPIO_FUNC_SPI);
    gpio_set_function(SD_SCK,  GPIO_FUNC_SPI);

    // Keep MISO from floating when the card is not driving it.
    gpio_pull_up(SD_MISO);
}

// Called by disk_initialize() on every attempt.
void init_sdcard_io(void)
{
    init_spi_sdcard();
    disable_sdcard();
    // With CS high and no clocks, an idle card leaves MISO high (pull-up).
    // A 0 here means MISO is shorted low, miswired, or the card is not
    // powered / not seated.
    printf("MISO idle level: %d\r\n", gpio_get(SD_MISO));
}

// Wiring check: remove the card, jumper MOSI (GPIO 31) to MISO (GPIO 28),
// define SD_LOOPBACK_TEST, and run sd_test(). Every byte must echo back.
// This verifies the SPI1 pin mapping and the board, independent of the card.
void sd_loopback_test(void)
{
    init_spi_sdcard();
    int bad = 0;
    for (int i = 0; i < 256; i++)
    {
        uint8_t rx = sdcard_write((uint8_t)i);
        if (rx != (uint8_t)i)
            bad++;
    }
    printf("SPI loopback: %d of 256 bytes wrong\r\n", bad);
}

// Called by disk_initialize() once the card is ready.
void sdcard_io_high_speed(void)
{
    // Re-initialize at the fast clock rather than changing the baud rate of
    // a running SPI block. The pins keep their SPI function; CS is high here.
    spi_init(spi1, SD_RUN_BAUD);
    spi_set_format(spi1, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
}

// Pin wiggle test: drives SCK, MOSI and CS as plain GPIO, one at a time,
// high for 3 s then low for 1 s. Measure each pin at the card socket with a
// multimeter or LED: it should read ~3.3 V while the console says that pin
// is high. This proves the signal physically reaches the card.
// SD_LOOPBACK_TEST cannot prove this for SCK, because the loopback passes
// even if the SCK wire is missing.
void sd_pin_wiggle_test(void)
{
    const uint pins[3] = { SD_SCK, SD_MOSI, SD_CSn };
    const char *names[3] = { "SCK (GPIO 30)", "MOSI (GPIO 31)", "CS (GPIO 29)" };

    for (int i = 0; i < 3; i++)
    {
        gpio_init(pins[i]);
        gpio_put(pins[i], 0);
        gpio_set_dir(pins[i], GPIO_OUT);
    }

    for (;;)
    {
        for (int i = 0; i < 3; i++)
        {
            printf("%s HIGH for 3 s\r\n", names[i]);
            gpio_put(pins[i], 1);
            sleep_ms(3000);
            gpio_put(pins[i], 0);
            sleep_ms(1000);
        }
    }
}

// Sends CMD0 by hand and prints the 16 bytes that follow. A working card
// answers 01 within the first 8 bytes. All FF = card silent. Anything else
// (for example 7F, FE, 80) means the card is answering but the bits are
// misaligned, which points to clock speed, signal quality or SPI mode.
void sd_raw_cmd0_dump(void)
{
    const uint8_t cmd0[6] = { 0x40, 0x00, 0x00, 0x00, 0x00, 0x95 };

    init_spi_sdcard();
    gpio_put(SD_CSn, 1);
    for (int i = 0; i < 20; i++)
        sdcard_write(0xFF);          // 160 clocks with CS high

    gpio_put(SD_CSn, 0);
    sdcard_write(0xFF);
    for (int i = 0; i < 6; i++)
        sdcard_write(cmd0[i]);

    printf("CMD0 response bytes:");
    for (int i = 0; i < 16; i++)
        printf(" %02X", sdcard_write(0xFF));
    printf("\r\n");

    gpio_put(SD_CSn, 1);
    sdcard_write(0xFF);
}

void sd_test(void)
{
    init_uart();
    init_uart_irq();
#ifdef SD_WIGGLE_TEST
    sd_pin_wiggle_test();            // never returns
#endif
#ifdef SD_LOOPBACK_TEST
    sd_loopback_test();
#endif
#ifdef SD_RAW_TEST
    sd_raw_cmd0_dump();
#endif
    init_sdcard_io();
    command_shell();

    for (;;)
        ;
}
