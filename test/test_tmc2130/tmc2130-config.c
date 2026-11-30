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
#define TMC2130_SPI_MODE 3
#define TMC2130_SPI_SPEED_HZ 100000u

#define REG_GCONF 0x00
#define REG_GSTAT 0x01
#define REG_IHOLD_IRUN 0x10
#define REG_TPOWERDOWN 0x11
#define REG_TSTEP 0x12
#define REG_TCOOLTHRS 0x14
#define REG_CHOPCONF 0x6c
#define REG_COOLCONF 0x6d
#define REG_DRV_STATUS 0x6f

#define DRV_STATUS_SG_RESULT_MASK 0x000003ffu
#define DRV_STATUS_STALLGUARD (1u << 24)
#define DRV_STATUS_STST (1u << 31)
#define TMC2130_STALLGUARD_TCOOLTHRS 0x000fffffu
#define TMC2130_STALLGUARD_SGT 10

typedef enum {
    ACTION_ENABLE,
    ACTION_DISABLE,
    ACTION_SG_RESULT,
    ACTION_SET_SGT,
} action_t;

static int motor_to_ce(unsigned motor, unsigned *ce)
{
    if (motor < 1 || motor > 4) {
        return -1;
    }
    *ce = motor + 1;
    return 0;
}

static uint8_t configured_current(const char *name, uint8_t fallback)
{
    const char *arg = getenv(name);
    char *end = NULL;
    long value;

    if (!arg) {
        return fallback;
    }

    errno = 0;
    value = strtol(arg, &end, 10);
    if (errno || !end || *end != '\0' || value < 0 || value > 31) {
        return fallback;
    }
    return (uint8_t)value;
}

static uint32_t build_ihold_irun(void)
{
    uint32_t hold_current = configured_current("HOTSHOT_HOLD_CURRENT", 8);
    uint32_t run_current = configured_current("HOTSHOT_RUN_CURRENT", 16);
    uint32_t hold_delay = 6;

    return hold_current | (run_current << 8) | (hold_delay << 16);
}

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

static void put_u32(uint8_t frame[5], uint32_t value)
{
    frame[1] = (uint8_t)(value >> 24);
    frame[2] = (uint8_t)(value >> 16);
    frame[3] = (uint8_t)(value >> 8);
    frame[4] = (uint8_t)value;
}

static int spi_write(int spi_fd, uint8_t reg, uint32_t value)
{
    uint8_t tx[5] = {reg | 0x80u, 0, 0, 0, 0};
    uint8_t rx[5] = {0};
    struct spi_ioc_transfer tr;
    int rc;

    put_u32(tx, value);
    memset(&tr, 0, sizeof(tr));
    tr.tx_buf = (unsigned long)tx;
    tr.rx_buf = (unsigned long)rx;
    tr.len = sizeof(tx);
    tr.speed_hz = TMC2130_SPI_SPEED_HZ;
    tr.bits_per_word = 8;

    rc = ioctl(spi_fd, SPI_IOC_MESSAGE(1), &tr);
    if (rc < 1) {
        fprintf(stderr, "SPI write reg 0x%02x failed: %s\n", reg,
                strerror(errno));
        return -1;
    }

    return 0;
}

static uint32_t read_u32(const uint8_t frame[5])
{
    return ((uint32_t)frame[1] << 24) | ((uint32_t)frame[2] << 16) |
           ((uint32_t)frame[3] << 8) | (uint32_t)frame[4];
}

static int spi_read(int spi_fd, uint8_t reg, uint32_t *value)
{
    uint8_t tx[5] = {reg & 0x7fu, 0, 0, 0, 0};
    uint8_t rx[5] = {0};
    struct spi_ioc_transfer tr;
    int rc;

    memset(&tr, 0, sizeof(tr));
    tr.tx_buf = (unsigned long)tx;
    tr.rx_buf = (unsigned long)rx;
    tr.len = sizeof(tx);
    tr.speed_hz = TMC2130_SPI_SPEED_HZ;
    tr.bits_per_word = 8;

    rc = ioctl(spi_fd, SPI_IOC_MESSAGE(1), &tr);
    if (rc < 1) {
        fprintf(stderr, "SPI read request reg 0x%02x failed: %s\n", reg,
                strerror(errno));
        return -1;
    }

    rc = ioctl(spi_fd, SPI_IOC_MESSAGE(1), &tr);
    if (rc < 1) {
        fprintf(stderr, "SPI read reg 0x%02x failed: %s\n", reg,
                strerror(errno));
        return -1;
    }

    *value = read_u32(rx);
    return 0;
}

static int configure_spi(int spi_fd)
{
    uint8_t mode = TMC2130_SPI_MODE;
    uint8_t bits = 8;
    uint32_t speed = TMC2130_SPI_SPEED_HZ;

    if (ioctl(spi_fd, SPI_IOC_WR_MODE, &mode) < 0 ||
        ioctl(spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        ioctl(spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0) {
        fprintf(stderr, "configure SPI failed: %s\n", strerror(errno));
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
        return TMC2130_STALLGUARD_SGT;
    }
    return sgt;
}

static int parse_action(const char *arg, action_t *action)
{
    if (strcmp(arg, "enable") == 0) {
        *action = ACTION_ENABLE;
        return 0;
    }
    if (strcmp(arg, "disable") == 0) {
        *action = ACTION_DISABLE;
        return 0;
    }
    if (strcmp(arg, "sg-result") == 0) {
        *action = ACTION_SG_RESULT;
        return 0;
    }
    if (strcmp(arg, "set-sgt") == 0) {
        *action = ACTION_SET_SGT;
        return 0;
    }
    return -1;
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
                "usage: %s <motor 1-4> enable|disable|sg-result|set-sgt [sgt]\n",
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

    if (action == ACTION_ENABLE) {
        int8_t sgt = configured_sgt();

        if (spi_write(spi_fd, REG_GSTAT, 0x00000007u) < 0 ||
            spi_write(spi_fd, REG_GCONF, 0x00000000u) < 0 ||
            spi_write(spi_fd, REG_IHOLD_IRUN, build_ihold_irun()) < 0 ||
            spi_write(spi_fd, REG_TPOWERDOWN, 10u) < 0 ||
            spi_write(spi_fd, REG_TCOOLTHRS,
                      TMC2130_STALLGUARD_TCOOLTHRS) < 0 ||
            spi_write(spi_fd, REG_COOLCONF, build_coolconf(sgt)) < 0 ||
            spi_write(spi_fd, REG_CHOPCONF, build_chopconf(1)) < 0) {
            goto out;
        }
        printf("motor %u CE%u enabled sgt %d\n", motor, ce, sgt);
    } else if (action == ACTION_DISABLE) {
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
        uint32_t sg_result;
        uint32_t tstep;
        int8_t sgt;
        uint8_t sg_window_active;

        if (spi_read(spi_fd, REG_TSTEP, &tstep) < 0 ||
            spi_read(spi_fd, REG_DRV_STATUS, &drv_status) < 0) {
            goto out;
        }

        if (argc == 4 && parse_sgt(argv[3], &sgt) < 0) {
            fprintf(stderr, "usage: %s <motor 1-4> sg-result [sgt]\n",
                    argv[0]);
            goto out;
        } else if (argc != 4) {
            sgt = configured_sgt();
        }
        sg_result = drv_status & DRV_STATUS_SG_RESULT_MASK;
        sg_window_active = tstep > 0 && tstep <= TMC2130_STALLGUARD_TCOOLTHRS;
        printf("motor %u CE%u tstep %u sg_window %u sgt %d sg_result %u drv_status 0x%08x stall %u standstill %u\n",
               motor, ce, tstep, sg_window_active, sgt, sg_result,
               drv_status, !!(drv_status & DRV_STATUS_STALLGUARD),
               !!(drv_status & DRV_STATUS_STST));
    }

    rc = 0;

out:
    close(spi_fd);
    return rc;
}
