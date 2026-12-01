#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "ff.h"			/* Obtains integer types */
#include "diskio.h"		/* Declarations of disk functions */
#include <stdio.h>

// Set to 1 to print each initialization step over the UART shell.
// Strip these out to remove logging
#define SD_DEBUG 0
#if SD_DEBUG
#define SD_LOG(...) printf(__VA_ARGS__)
#else
#define SD_LOG(...) ((void)0)
#endif

spi_inst_t *sd = spi1; // the SPI interface to use for the SD card

// All waits are bounded by time, not by byte counts, so they behave the
// same at any SPI clock.
#define SD_INIT_TIMEOUT_MS   1000  // ACMD41 poll limit (spec: up to 1 s)
#define SD_READY_TIMEOUT_MS  500   // wait for card to stop being busy
#define SD_TOKEN_TIMEOUT_MS  250   // wait for 0xFE data start token
#define SD_WRITE_TIMEOUT_MS  500   // wait for internal write to finish
#define SD_R1_POLL_BYTES     16    // spec says R1 arrives within 8 bytes
#define SD_INIT_ATTEMPTS     3      // full re-initialization attempts

#define OCR_CCS 0x40000000UL       // card capacity status (1 = SDHC/SDXC)

static DSTATUS sdcard_status = STA_NOINIT;
static bool sd_block_addressing = false; // true = SDHC/SDXC, false = byte addressing

// Weak definitions for the functions that must be implemented elsewhere
// to allow the SPI interface for the SD card to work.
__attribute((weak)) void init_sdcard_io() {
    puts("init_sdcard_io() not implemented.");
}
__attribute((weak)) void sdcard_io_high_speed(void) {
    puts("sdcard_io_high_speed() not implemented.");
}
__attribute((weak)) void enable_sdcard(void) {
    puts("enable_sdcard() not implemented.");
}
__attribute((weak)) void disable_sdcard(void) {
    puts("disable_sdcard() not implemented.");
}

// Make sure the receive FIFO of the SPI interface is clear.
static void spi_clear_rxfifo(spi_inst_t *s) {
    while (spi_is_readable(s)) {
        (void)spi_get_hw(s)->dr;
    }
}

// Write a single byte to the SD card interface and read a value back.
uint8_t sdcard_write(uint8_t b)
{
    uint8_t received = 0xFF;
    spi_write_read_blocking(sd, &b, &received, 1);
    return received;
}

// Send >= 74 clocks with CS high and MOSI high (20 bytes = 160 clocks,
// matching the raw CMD0 test) to put the card into SPI-mode startup.
static void sdcard_init_clock(void)
{
    for (int i = 0; i < 20; i++)
        sdcard_write(0xFF);
}

// Poll until the card releases the busy signal (MISO returns 0xFF).
static bool sdcard_wait_ready(uint32_t timeout_ms)
{
    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
    do {
        if (sdcard_write(0xFF) == 0xFF)
            return true;
    } while (!time_reached(deadline));
    return false;
}

// Send a command, argument, and CRC value to the card, then wait for the
// R1 response. Returns the R1 byte, or 0xFF if the card never answered.
// CS must already be asserted.
static uint8_t sdcard_cmd(uint8_t cmd, uint32_t arg, uint8_t crc)
{
    // The card must not be busy when a command starts (CMD0 excepted).
    if (cmd != 0 && !sdcard_wait_ready(SD_READY_TIMEOUT_MS))
        return 0xFF;

    sdcard_write(0x40 | cmd);
    sdcard_write((arg >> 24) & 0xFF);
    sdcard_write((arg >> 16) & 0xFF);
    sdcard_write((arg >> 8) & 0xFF);
    sdcard_write(arg & 0xFF);
    sdcard_write(crc);

    uint8_t r = 0xFF;
    for (int i = 0; i < SD_R1_POLL_BYTES; i++) {
        r = sdcard_write(0xFF);
        if (!(r & 0x80)) break; // R1 always has bit 7 clear
    }
    return r;
}

// Application-specific command: CMD55 (argument 0) followed by ACMDn.
static uint8_t sdcard_acmd(uint8_t cmd, uint32_t arg)
{
    uint8_t r = sdcard_cmd(55, 0, 0x01);
    if (r > 0x01)
        return r;
    return sdcard_cmd(cmd, arg, 0x01);
}

// Read the 4 trailing bytes of an R3 / R7 response.
static uint32_t sdcard_read32(void)
{
    uint32_t value = 0;
    for (int i = 0; i < 4; i++)
        value = (value << 8) | sdcard_write(0xFF);
    return value;
}

// Read a data block (after a read command was accepted). CS must be low.
static bool sdcard_readblock(uint8_t *buffer, size_t len)
{
    absolute_time_t deadline = make_timeout_time_ms(SD_TOKEN_TIMEOUT_MS);
    uint8_t token;
    do {
        token = sdcard_write(0xFF);
    } while (token == 0xFF && !time_reached(deadline));

    if (token != 0xFE)
        return false;

    spi_read_blocking(sd, 0xFF, buffer, len);
    sdcard_write(0xFF); // CRC (ignored)
    sdcard_write(0xFF);
    return true;
}

// Write a data block (after a write command was accepted). CS must be low.
static bool sdcard_writeblock(const uint8_t *buffer, size_t len)
{
    sdcard_write(0xFF);       // one byte of spacing
    sdcard_write(0xFE);       // start data token
    spi_write_blocking(sd, buffer, len);
    sdcard_write(0xFF);       // CRC (ignored in SPI mode)
    sdcard_write(0xFF);

    // data response token: xxx0sss1, status 010 (0x05) = accepted
    uint8_t resp = 0xFF;
    for (int i = 0; i < SD_R1_POLL_BYTES && resp == 0xFF; i++)
        resp = sdcard_write(0xFF);
    if ((resp & 0x1F) != 0x05)
        return false;

    // card holds MISO low while it programs the block
    return sdcard_wait_ready(SD_WRITE_TIMEOUT_MS);
}



/*-----------------------------------------------------------------------*/
/* Initialize a Drive                                                    */
/*-----------------------------------------------------------------------*/

// One initialization attempt. Returns true when the card is ready.
// Every exit path releases CS (disable_sdcard) before returning.
static bool sdcard_start(void)
{
    uint8_t r;
    bool v2 = false;

    disable_sdcard();
    sdcard_init_clock();       // >= 74 clocks with CS high
    spi_clear_rxfifo(sd);

    // CMD0: software reset, expect R1 = 0x01 (idle). Retry a few times.
    bool idle = false;
    for (int i = 0; i < 10 && !idle; i++) {
        enable_sdcard();
        r = sdcard_cmd(0, 0x00000000, 0x95);
        idle = (r == 0x01);
        disable_sdcard();
        SD_LOG("CMD0 try %d -> 0x%02X\r\n", i, r);
        if (!idle)
            sleep_ms(5);
    }
    if (!idle)
        return false;

    // CMD8: check voltage range. v2 cards echo 0x1AA, v1 cards reject it
    // as an illegal command.
    enable_sdcard();
    r = sdcard_cmd(8, 0x000001AA, 0x87);
    SD_LOG("CMD8 -> 0x%02X\r\n", r);
    if (r == 0x01) {
        uint32_t r7 = sdcard_read32();
        disable_sdcard();
        SD_LOG("CMD8 echo 0x%08lX\r\n", (unsigned long)r7);
        if ((r7 & 0xFFF) != 0x1AA)
            return false;      // voltage not supported / bad echo
        v2 = true;
    } else if (r & 0x04) {
        disable_sdcard();      // illegal command: SD v1 card
    } else {
        disable_sdcard();      // no or unexpected response
        return false;
    }

    // ACMD41: leave idle state. Set HCS only if the card is v2.
    // Poll until R1 == 0 or the 1 second limit expires.
    absolute_time_t deadline = make_timeout_time_ms(SD_INIT_TIMEOUT_MS);
    do {
        enable_sdcard();
        r = sdcard_acmd(41, v2 ? 0x40000000UL : 0x00000000UL);
        disable_sdcard();
        if (r == 0x00)
            break;
        sleep_ms(1);
    } while (!time_reached(deadline));
    SD_LOG("ACMD41 -> 0x%02X\r\n", r);
    if (r != 0x00)
        return false;

    // CMD58: read OCR. CCS tells us SDHC/SDXC (block addressing) vs
    // standard capacity (byte addressing). Only v2 cards can be SDHC.
    sd_block_addressing = false;
    if (v2) {
        enable_sdcard();
        r = sdcard_cmd(58, 0x00000000, 0x01);
        if (r != 0x00) {
            disable_sdcard();
            return false;
        }
        uint32_t ocr = sdcard_read32();
        disable_sdcard();
        sd_block_addressing = (ocr & OCR_CCS) != 0;
        SD_LOG("OCR 0x%08lX (%s)\r\n", (unsigned long)ocr,
               sd_block_addressing ? "SDHC/SDXC" : "standard capacity");
    }

    // CMD16: force 512-byte blocks. Required for standard capacity cards,
    // ignored by SDHC/SDXC (always 512).
    if (!sd_block_addressing) {
        enable_sdcard();
        r = sdcard_cmd(16, 512, 0x01);
        disable_sdcard();
        if (r != 0x00)
            return false;
    }

    return true;
}

DSTATUS disk_initialize (
	BYTE pdrv				/* Physical drive number to identify the drive */
)
{
    if (pdrv != 0)
        return STA_NOINIT;

    sdcard_status = STA_NOINIT;

    for (int attempt = 0; attempt < SD_INIT_ATTEMPTS; attempt++) {
        // Drops back to the slow clock if a previous attempt got faster.
        init_sdcard_io();

        // Catch the case that the SPI layer is not implemented yet.
        if (!(spi_get_hw(sd)->cr1 & SPI_SSPCR1_SSE_BITS))
            return STA_NOINIT;

        if (sdcard_start()) {
            sdcard_io_high_speed();
            sdcard_status = 0;
            return 0;
        }
        sleep_ms(50);
    }

    disable_sdcard();
    return STA_NOINIT;
}



/*-----------------------------------------------------------------------*/
/* Get Drive Status                                                      */
/*-----------------------------------------------------------------------*/

// FatFs calls this very often, so it only reports the cached state. It
// no longer talks to the card and always leaves CS released.
DSTATUS disk_status (
    BYTE pdrv       /* Physical drive number to identify the drive */
)
{
    if (pdrv != 0)
        return STA_NOINIT;
    return sdcard_status;
}



/*-----------------------------------------------------------------------*/
/* Read Sector(s)                                                        */
/*-----------------------------------------------------------------------*/

DRESULT disk_read (
	BYTE pdrv,		/* Physical drive number to identify the drive */
	BYTE *buffer,	/* Data buffer to store read data */
	LBA_t sector,	/* Start sector in LBA */
	UINT count		/* Number of sectors to read */
)
{
    DRESULT status = RES_OK;

    if (pdrv != 0 || count == 0)
        return RES_PARERR;
    if (sdcard_status & STA_NOINIT)
        return RES_NOTRDY;

    enable_sdcard();
    for (UINT c = 0; c < count; c++) {
        DWORD lba = (DWORD)sector + c;
        DWORD arg = sd_block_addressing ? lba : (lba << 9);

        if (sdcard_cmd(17, arg, 0x01) != 0x00 ||
            !sdcard_readblock(&buffer[512 * c], 512)) {
            status = RES_ERROR;
            break;
        }
    }
    disable_sdcard();
    return status;
}



/*-----------------------------------------------------------------------*/
/* Write Sector(s)                                                       */
/*-----------------------------------------------------------------------*/

#if FF_FS_READONLY == 0

DRESULT disk_write (
	BYTE pdrv,			/* Physical drive number to identify the drive */
	const BYTE *buffer,	/* Data to be written */
	LBA_t sector,		/* Start sector in LBA */
	UINT count			/* Number of sectors to write */
)
{
    DRESULT status = RES_OK;

    if (pdrv != 0 || count == 0)
        return RES_PARERR;
    if (sdcard_status & STA_NOINIT)
        return RES_NOTRDY;

    enable_sdcard();
    for (UINT c = 0; c < count; c++) {
        DWORD lba = (DWORD)sector + c;
        DWORD arg = sd_block_addressing ? lba : (lba << 9);

        if (sdcard_cmd(24, arg, 0x01) != 0x00 ||
            !sdcard_writeblock(&buffer[512 * c], 512)) {
            status = RES_ERROR;
            break;
        }
    }
    disable_sdcard();
    return status;
}

#endif


/*-----------------------------------------------------------------------*/
/* Miscellaneous Functions                                               */
/*-----------------------------------------------------------------------*/

DRESULT disk_ioctl (
	BYTE pdrv,		/* Physical drive number (0..) */
	BYTE cmd,		/* Control code */
	void *buff		/* Buffer to send/receive control data */
)
{
    DRESULT res = RES_ERROR;
    BYTE csd[16];

    if (pdrv != 0)
        return RES_PARERR;
    if (sdcard_status & STA_NOINIT)
        return RES_NOTRDY;

    switch (cmd) {
    case CTRL_SYNC: // wait for any internal write to finish
        enable_sdcard();
        res = sdcard_wait_ready(SD_WRITE_TIMEOUT_MS) ? RES_OK : RES_ERROR;
        disable_sdcard();
        return res;

    case GET_SECTOR_COUNT: // number of 512-byte sectors
        enable_sdcard();
        if (sdcard_cmd(9, 0x00000000, 0x01) == 0x00 &&
            sdcard_readblock(csd, 16)) {
            DWORD sectors;
            if ((csd[0] >> 6) == 1) {
                // CSD v2.0 (SDHC/SDXC): (C_SIZE + 1) * 512 KiB
                DWORD c_size = ((DWORD)(csd[7] & 0x3F) << 16) |
                               ((DWORD)csd[8] << 8) | csd[9];
                sectors = (c_size + 1) << 10;
            } else {
                // CSD v1.0 (standard capacity)
                DWORD n = (csd[5] & 0x0F) + ((csd[10] & 0x80) >> 7) +
                          ((csd[9] & 0x03) << 1) + 2;
                DWORD c_size = ((DWORD)(csd[8] >> 6)) | ((DWORD)csd[7] << 2) |
                               ((DWORD)(csd[6] & 0x03) << 10);
                sectors = (c_size + 1) << (n - 9);
            }
            *(DWORD *)buff = sectors;
            res = RES_OK;
        }
        disable_sdcard();
        return res;

    case GET_SECTOR_SIZE:
        *(WORD *)buff = 512;
        return RES_OK;

    case GET_BLOCK_SIZE: // erase block size in sectors
        *(DWORD *)buff = 256; // 128 KiB
        return RES_OK;

    default:
        return RES_PARERR;
    }
}
