#include <stdint.h>
#include <stddef.h>
#include "rtc.h"
#include "io.h"

static uint8_t rtc_read(uint8_t reg)
{
    outb(RTC_INDEX, reg);
    return inb(RTC_DATA);
}

static void rtc_write(uint8_t reg, uint8_t val)
{
    outb(RTC_INDEX, reg);
    outb(RTC_DATA, val);
}

static uint8_t bcd_to_bin(uint8_t val)
{
    return ((val >> 4) * 10) + (val & 0xF);
}

void rtc_init(void)
{
    uint8_t status_b = rtc_read(RTC_STATUS_B);
    if (!(status_b & (1u << 2))) {
        status_b |= (1u << 2);
        rtc_write(RTC_STATUS_B, status_b);
    }
}

struct rtc_time rtc_get_time(void)
{
    struct rtc_time t;
    uint8_t status_b = rtc_read(RTC_STATUS_B);
    int bcd = !(status_b & (1u << 2));

    for (unsigned i = 0; rtc_read(RTC_STATUS_A) & RTC_STATUS_A_UIP; i++)
        if (i >= 100000) return (struct rtc_time){0};

    t.second = rtc_read(RTC_SECOND);
    t.minute = rtc_read(RTC_MINUTE);
    t.hour = rtc_read(RTC_HOUR);
    t.day = rtc_read(RTC_DAY);
    t.month = rtc_read(RTC_MONTH);
    t.year = rtc_read(RTC_YEAR);
    t.century = rtc_read(0x32);

    bool pm = t.hour & 0x80;
    t.hour &= 0x7f;
    if (bcd) {
        t.second = bcd_to_bin(t.second);
        t.minute = bcd_to_bin(t.minute);
        t.hour = bcd_to_bin(t.hour);
        t.day = bcd_to_bin(t.day);
        t.month = bcd_to_bin(t.month);
        t.year = bcd_to_bin(t.year);
        if (t.century) t.century = bcd_to_bin(t.century);
    }

    if (!(status_b & 2)) t.hour = t.hour % 12 + (pm ? 12 : 0);
    if (t.century == 19 || t.century == 20 || t.century == 21) {
        t.year += t.century * 100;
    } else if (t.year < 70) {
        t.year += 2000;
    } else {
        t.year += 1900;
    }

    return t;
}

uint32_t rtc_get_epoch(void)
{
    struct rtc_time t = rtc_get_time();
    if (t.year < 1970 || t.year > 2105 || !t.month || t.month > 12 ||
        !t.day || t.day > 31 || t.hour > 23 || t.minute > 59 || t.second > 59) return 0;
    static const int mdays[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    unsigned days = mdays[t.month - 1] + t.day - 1;
    for (int year = 1970; year <= t.year; year++) {
        if (year < t.year) days += 365;
        if ((year < t.year || t.month > 2) && year % 4 == 0 &&
            (year % 100 != 0 || year % 400 == 0)) days++;
    }
    uint32_t epoch = days * 86400u;
    epoch += t.hour * 3600;
    epoch += t.minute * 60;
    epoch += t.second;

    return epoch;
}

void rtc_delay_ms(uint32_t ms)
{
    for (volatile uint32_t i = 0; i < ms * 1000; i++) {
        __asm__ __volatile__("" ::: "memory");
    }
}
