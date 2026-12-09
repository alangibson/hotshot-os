/*
 * Standalone TMC5160 SilentStepStick helper for the hotshot-os motor tests.
 * Talks to /dev/spidev0.<motor+1> directly; does not use the hotshot driver.
 *
 *   tmc5160-config <motor 1-4> status
 *   tmc5160-config <motor 1-4> enable
 *   tmc5160-config <motor 1-4> disable
 *   tmc5160-config <motor 1-4> sg-result [sgt]
 *   tmc5160-config <motor 1-4> set-sgt <-64..63>
 *
 * Environment overrides (same defaults as the hotshot driver):
 *   HOTSHOT_RUN_CURRENT_MA   run current, mA RMS   (default 800, max 2900)
 *   HOTSHOT_HOLD_CURRENT_MA  hold current, mA RMS  (default 400)
 *   HOTSHOT_RSENSE_MOHM      sense resistor, mOhm  (default 75)
 *   HOTSHOT_SGT              StallGuard threshold  (default 10)
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SPI_DEVICE_TEMPLATE "/dev/spidev0.%u"
#define TMC5160_SPI_MODE 3
#define TMC5160_SPI_SPEED_HZ 100000u

#define REG_GCONF 0x00
#define REG_GSTAT 0x01
#define REG_IOIN 0x04
#define REG_SHORT_CONF 0x09
#define REG_DRV_CONF 0x0a
#define REG_GLOBALSCALER 0x0b
#define REG_IHOLD_IRUN 0x10
#define REG_TPOWERDOWN 0x11
#define REG_TSTEP 0x12
#define REG_TCOOLTHRS 0x14
#define REG_CHOPCONF 0x6c
#define REG_COOLCONF 0x6d
#define REG_DRV_STATUS 0x6f

#define TMC5160_VERSION 0x30u
#define IOIN_SD_MODE (1u << 6)

/* S2VS_LEVEL 6, S2G_LEVEL 6, SHORTFILTER 1 (1 us) */
#define TMC5160_SHORT_CONF 0x00010606u
/* BBMTIME 0, BBMCLKS 4, OTSELECT 150 C, DRVSTRENGTH 0 (weak) */
#define TMC5160_DRV_CONF 0x00000400u

#define TMC5160_VFS_MV 325u
#define TMC5160_GLOBALSCALER_MIN 32u
#define TMC5160_GLOBALSCALER_MAX 256u
#define BOARD_MAX_CURRENT_MA 2900u

#define DRV_STATUS_SG_RESULT_MASK 0x000003ffu
#define DRV_STATUS_S2VSA (1u << 12)
#define DRV_STATUS_S2VSB (1u << 13)
#define DRV_STATUS_STEALTH (1u << 14)
#define DRV_STATUS_STALLGUARD (1u << 24)
#define DRV_STATUS_OT (1u << 25)
#define DRV_STATUS_OTPW (1u << 26)
#define DRV_STATUS_S2GA (1u << 27)
#define DRV_STATUS_S2GB (1u << 28)
#define DRV_STATUS_OLA (1u << 29)
#define DRV_STATUS_OLB (1u << 30)
#define DRV_STATUS_STST (1u << 31)
#define TMC5160_STALLGUARD_TCOOLTHRS 0x000fffffu
#define TMC5160_STALLGUARD_SGT 10

typedef enum {
    ACTION_STATUS,
    ACTION_ENABLE,
    ACTION_DISABLE,
    ACTION_SG_RESULT,
    ACTION_SET_SGT,
} action_t;

typedef struct {
    uint32_t rsense_mohm;
    uint32_t run_ma;
    uint32_t hold_ma;
    uint32_t full_scale_ma;
    uint32_t scaler; /* 32..256 */
    uint8_t irun;
    uint8_t ihold;
} current_t;

static int motor_to_ce(unsigned motor, unsigned *ce)
{
    if (motor < 1 || motor > 4) {
        return -1;
    }
    *ce = motor + 1;
    return 0;
}

static uint32_t env_u32(const char *name, uint32_t fallback, uint32_t min,
                        uint32_t max)
{
    const char *arg = getenv(name);
    char *end = NULL;
    long value;

    if (!arg) {
        return fallback;
    }
    errno = 0;
    value = strtol(arg, &end, 10);
    if (errno || !end || *end != '\0' || value < (long)min ||
        value > (long)max) {
        fprintf(stderr, "ignoring %s=%s (range %u..%u)\n", name, arg, min,
                max);
        return fallback;
    }
    return (uint32_t)value;
}

/* Same math as hotshot-driver/tmc5160ss.c. */
static uint32_t full_scale_ma(uint32_t rsense_mohm)
{
    return (uint32_t)((uint64_t)TMC5160_VFS_MV * 1000000u /
                      ((uint64_t)rsense_mohm * 1414u));
}

static uint32_t global_scaler(uint32_t run_ma, uint32_t fs_ma)
{
    uint32_t scaler = (uint32_t)(((uint64_t)run_ma * 256u + fs_ma - 1u) / fs_ma);

    if (scaler < TMC5160_GLOBALSCALER_MIN) {
        scaler = TMC5160_GLOBALSCALER_MIN;
    }
    if (scaler > TMC5160_GLOBALSCALER_MAX) {
        scaler = TMC5160_GLOBALSCALER_MAX;
    }
    return scaler;
}

static uint8_t current_scale(uint32_t current_ma, uint32_t fs_ma)
{
    uint32_t steps = (current_ma * 32u + fs_ma / 2u) / fs_ma;

    if (steps == 0) {
        return 0;
    }
    steps -= 1u;
    return steps > 31u ? 31u : (uint8_t)steps;
}

static current_t configured_current(void)
{
    current_t c;
    uint32_t scaled_fs;

    c.rsense_mohm = env_u32("HOTSHOT_RSENSE_MOHM", 75, 10, 1000);
    c.run_ma = env_u32("HOTSHOT_RUN_CURRENT_MA", 800, 1, BOARD_MAX_CURRENT_MA);
    c.hold_ma = env_u32("HOTSHOT_HOLD_CURRENT_MA", 400, 0,
                        BOARD_MAX_CURRENT_MA);
    c.full_scale_ma = full_scale_ma(c.rsense_mohm);
    c.scaler = global_scaler(c.run_ma, c.full_scale_ma);
    scaled_fs = c.full_scale_ma * c.scaler / 256u;
    c.irun = current_scale(c.run_ma, scaled_fs);
    c.ihold = current_scale(c.hold_ma, scaled_fs);
    return c;
}

static uint32_t build_ihold_irun(const current_t *c)
{
    return c->ihold | ((uint32_t)c->irun << 8) | (6u << 16);
}

/* No vsense on the TMC5160 (bit 17 reserved). */
static uint32_t build_chopconf(uint8_t enabled)
{
    uint32_t toff = enabled ? 4u : 0u;
    uint32_t hstrt = 4u;
    uint32_t hend = 1u;
    uint32_t tbl = 2u;
    uint32_t mres_16_microsteps = 4u;

    return toff | (hstrt << 4) | (hend << 7) | (tbl << 15) |
           (mres_16_microsteps << 24) | (1u << 28);
}

static uint32_t build_coolconf(int8_t sgt)
{
    return ((uint32_t)sgt & 0x7fu) << 16;
}

static int spi_transfer(int spi_fd, uint8_t tx[5], uint8_t rx[5])
{
    struct spi_ioc_transfer tr;

    memset(&tr, 0, sizeof(tr));
    tr.tx_buf = (unsigned long)tx;
    tr.rx_buf = (unsigned long)rx;
    tr.len = 5;
    tr.speed_hz = TMC5160_SPI_SPEED_HZ;
    tr.bits_per_word = 8;
    return ioctl(spi_fd, SPI_IOC_MESSAGE(1), &tr) < 1 ? -1 : 0;
}

static int spi_write(int spi_fd, uint8_t reg, uint32_t value)
{
    uint8_t tx[5] = {reg | 0x80u, (uint8_t)(value >> 24),
                     (uint8_t)(value >> 16), (uint8_t)(value >> 8),
                     (uint8_t)value};
    uint8_t rx[5] = {0};

    if (spi_transfer(spi_fd, tx, rx) < 0) {
        fprintf(stderr, "SPI write reg 0x%02x failed: %s\n", reg,
                strerror(errno));
        return -1;
    }
    return 0;
}

static int spi_read(int spi_fd, uint8_t reg, uint32_t *value)
{
    uint8_t tx[5] = {reg & 0x7fu, 0, 0, 0, 0};
    uint8_t rx[5] = {0};

    /* Pipelined read: the second transfer returns the first's register. */
    if (spi_transfer(spi_fd, tx, rx) < 0 || spi_transfer(spi_fd, tx, rx) < 0) {
        fprintf(stderr, "SPI read reg 0x%02x failed: %s\n", reg,
                strerror(errno));
        return -1;
    }
    *value = ((uint32_t)rx[1] << 24) | ((uint32_t)rx[2] << 16) |
             ((uint32_t)rx[3] << 8) | (uint32_t)rx[4];
    return 0;
}

static int configure_spi(int spi_fd)
{
    uint8_t mode = TMC5160_SPI_MODE;
    uint8_t bits = 8;
    uint32_t speed = TMC5160_SPI_SPEED_HZ;

    if (ioctl(spi_fd, SPI_IOC_WR_MODE, &mode) < 0 ||
        ioctl(spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        ioctl(spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0) {
        fprintf(stderr, "configure SPI failed: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

/* Refuse to drive anything that is not a STEP/DIR TMC5160. */
static int check_identity(int spi_fd, unsigned motor, unsigned ce)
{
    uint32_t ioin;
    uint32_t version;

    if (spi_read(spi_fd, REG_IOIN, &ioin) < 0) {
        return -1;
    }
    version = ioin >> 24;
    if (version != TMC5160_VERSION) {
        fprintf(stderr,
                "motor %u CE%u: IOIN 0x%08x VERSION 0x%02x is not a TMC5160 (0x30)%s\n",
                motor, ce, ioin, version,
                version == 0x11u ? "; TMC2130: use ../test_tmc2130"
                : (version == 0x00u || version == 0xffu)
                    ? "; no module, no VIO/VM, or SPI broken"
                    : "");
        return -1;
    }
    if (!(ioin & IOIN_SD_MODE)) {
        fprintf(stderr,
                "motor %u CE%u: TMC5160 SD_MODE = 0 (internal motion controller); STEP/DIR needs SD_MODE = 1\n",
                motor, ce);
        return -1;
    }
    return 0;
}

static int parse_motor(const char *arg, unsigned *motor)
{
    char *end = NULL;
    long value;

    errno = 0;
    value = strtol(arg, &end, 10);
    if (errno || !end || *end != '\0' || value < 1 || value > 4) {
        return -1;
    }
    *motor = (unsigned)value;
    return 0;
}

static int parse_sgt(const char *arg, int8_t *sgt)
{
    char *end = NULL;
    long value;

    errno = 0;
    value = strtol(arg, &end, 10);
    if (errno || !end || *end != '\0' || value < -64 || value > 63) {
        return -1;
    }
    *sgt = (int8_t)value;
    return 0;
}

static int8_t configured_sgt(void)
{
    const char *arg = getenv("HOTSHOT_SGT");
    int8_t sgt;

    if (!arg || parse_sgt(arg, &sgt) < 0) {
        return TMC5160_STALLGUARD_SGT;
    }
    return sgt;
}

static int parse_action(const char *arg, action_t *action)
{
    static const struct {
        const char *name;
        action_t action;
    } actions[] = {
        {"status", ACTION_STATUS},       {"enable", ACTION_ENABLE},
        {"disable", ACTION_DISABLE},     {"sg-result", ACTION_SG_RESULT},
        {"set-sgt", ACTION_SET_SGT},
    };
    unsigned i;

    for (i = 0; i < sizeof(actions) / sizeof(actions[0]); i++) {
        if (strcmp(arg, actions[i].name) == 0) {
            *action = actions[i].action;
            return 0;
        }
    }
    return -1;
}

static void print_faults(uint32_t drv_status)
{
    printf(" s2ga %u s2gb %u s2vsa %u s2vsb %u ola %u olb %u otpw %u ot %u",
           !!(drv_status & DRV_STATUS_S2GA), !!(drv_status & DRV_STATUS_S2GB),
           !!(drv_status & DRV_STATUS_S2VSA), !!(drv_status & DRV_STATUS_S2VSB),
           !!(drv_status & DRV_STATUS_OLA), !!(drv_status & DRV_STATUS_OLB),
           !!(drv_status & DRV_STATUS_OTPW), !!(drv_status & DRV_STATUS_OT));
}

static int do_status(int spi_fd, unsigned motor, unsigned ce)
{
    uint32_t ioin, gstat, gscaler, drv_status;

    if (spi_read(spi_fd, REG_IOIN, &ioin) < 0 ||
        spi_read(spi_fd, REG_GSTAT, &gstat) < 0 ||
        spi_read(spi_fd, REG_GLOBALSCALER, &gscaler) < 0 ||
        spi_read(spi_fd, REG_DRV_STATUS, &drv_status) < 0) {
        return -1;
    }
    printf("motor %u CE%u ioin 0x%08x version 0x%02x sd_mode %u drv_enn %u "
           "gstat 0x%x (reset %u drv_err %u uv_cp %u) globalscaler %u "
           "drv_status 0x%08x",
           motor, ce, ioin, ioin >> 24, !!(ioin & IOIN_SD_MODE),
           !!(ioin & (1u << 4)), gstat & 7u, gstat & 1u, !!(gstat & 2u),
           !!(gstat & 4u), gscaler & 0xffu, drv_status);
    print_faults(drv_status);
    printf("\n");
    return 0;
}

static int do_enable(int spi_fd, unsigned motor, unsigned ce)
{
    current_t c = configured_current();
    int8_t sgt = configured_sgt();
    uint32_t gscaler = c.scaler >= TMC5160_GLOBALSCALER_MAX ? 0u : c.scaler;

    if (check_identity(spi_fd, motor, ce) < 0 ||
        spi_write(spi_fd, REG_GSTAT, 0x00000007u) < 0 ||
        spi_write(spi_fd, REG_GCONF, 0x00000000u) < 0 ||
        spi_write(spi_fd, REG_SHORT_CONF, TMC5160_SHORT_CONF) < 0 ||
        spi_write(spi_fd, REG_DRV_CONF, TMC5160_DRV_CONF) < 0 ||
        spi_write(spi_fd, REG_GLOBALSCALER, gscaler) < 0 ||
        spi_write(spi_fd, REG_IHOLD_IRUN, build_ihold_irun(&c)) < 0 ||
        spi_write(spi_fd, REG_TPOWERDOWN, 10u) < 0 ||
        spi_write(spi_fd, REG_TCOOLTHRS, TMC5160_STALLGUARD_TCOOLTHRS) < 0 ||
        spi_write(spi_fd, REG_COOLCONF, build_coolconf(sgt)) < 0 ||
        spi_write(spi_fd, REG_CHOPCONF, build_chopconf(1)) < 0) {
        return -1;
    }
    printf("motor %u CE%u enabled rsense %u mOhm run %u mA hold %u mA "
           "globalscaler %u irun %u ihold %u sgt %d\n",
           motor, ce, c.rsense_mohm, c.run_ma, c.hold_ma, c.scaler, c.irun,
           c.ihold, sgt);
    return 0;
}

int main(int argc, char **argv)
{
    char spi_device[32];
    unsigned motor;
    unsigned ce;
    action_t action;
    int spi_fd;
    int rc = 1;

    if ((argc != 3 && argc != 4) || parse_motor(argv[1], &motor) < 0 ||
        parse_action(argv[2], &action) < 0 || motor_to_ce(motor, &ce) < 0) {
        fprintf(stderr,
                "usage: %s <motor 1-4> status|enable|disable|sg-result|set-sgt [sgt]\n",
                argv[0]);
        return 2;
    }

    snprintf(spi_device, sizeof(spi_device), SPI_DEVICE_TEMPLATE, ce);
    spi_fd = open(spi_device, O_RDWR);
    if (spi_fd < 0) {
        fprintf(stderr, "open %s failed: %s\n", spi_device, strerror(errno));
        return 1;
    }

    if (configure_spi(spi_fd) < 0) {
        goto out;
    }

    if (action == ACTION_STATUS) {
        /* Prints the registers, then fails unless this is a STEP/DIR
           TMC5160, so scripts can stop before moving anything. */
        if (do_status(spi_fd, motor, ce) < 0 ||
            check_identity(spi_fd, motor, ce) < 0) {
            goto out;
        }
    } else if (action == ACTION_ENABLE) {
        if (do_enable(spi_fd, motor, ce) < 0) {
            goto out;
        }
    } else if (action == ACTION_DISABLE) {
        /* Bridge off; harmless on an empty socket or another chip. */
        if (spi_write(spi_fd, REG_CHOPCONF, build_chopconf(0)) < 0) {
            goto out;
        }
        printf("motor %u CE%u disabled\n", motor, ce);
    } else if (action == ACTION_SET_SGT) {
        int8_t sgt;

        if (argc != 4 || parse_sgt(argv[3], &sgt) < 0) {
            fprintf(stderr, "usage: %s <motor 1-4> set-sgt <-64..63>\n",
                    argv[0]);
            goto out;
        }
        if (spi_write(spi_fd, REG_COOLCONF, build_coolconf(sgt)) < 0) {
            goto out;
        }
        printf("motor %u CE%u sgt %d\n", motor, ce, sgt);
    } else {
        uint32_t drv_status;
        uint32_t tstep;
        int8_t sgt;

        if (argc == 4 && parse_sgt(argv[3], &sgt) < 0) {
            fprintf(stderr, "usage: %s <motor 1-4> sg-result [sgt]\n",
                    argv[0]);
            goto out;
        } else if (argc != 4) {
            sgt = configured_sgt();
        }
        if (spi_read(spi_fd, REG_TSTEP, &tstep) < 0 ||
            spi_read(spi_fd, REG_DRV_STATUS, &drv_status) < 0) {
            goto out;
        }
        printf("motor %u CE%u tstep %u sg_window %u sgt %d sg_result %u "
               "drv_status 0x%08x stall %u standstill %u stealth %u",
               motor, ce, tstep,
               tstep > 0 && tstep <= TMC5160_STALLGUARD_TCOOLTHRS, sgt,
               drv_status & DRV_STATUS_SG_RESULT_MASK, drv_status,
               !!(drv_status & DRV_STATUS_STALLGUARD),
               !!(drv_status & DRV_STATUS_STST),
               !!(drv_status & DRV_STATUS_STEALTH));
        print_faults(drv_status);
        printf("\n");
    }

    rc = 0;

out:
    close(spi_fd);
    return rc;
}
