#ifndef RTC_H
#define RTC_H

#include <stdint.h>
#include <stdbool.h>

#define RTC_INDEX    0x70
#define RTC_DATA     0x71

#define RTC_SECOND   0x00
#define RTC_MINUTE   0x02
#define RTC_HOUR     0x04
#define RTC_DAY      0x07
#define RTC_MONTH    0x08
#define RTC_YEAR     0x09
#define RTC_STATUS_A 0x0A
#define RTC_STATUS_B 0x0B
#define RTC_STATUS_C 0x0C

#define RTC_STATUS_A_UIP  (1u << 7)

struct rtc_time {
    uint8_t second;
    uint8_t minute;
    uint8_t hour;
    uint8_t day;
    uint8_t month;
    uint16_t year;
    uint8_t century;
};

void rtc_init(void);
struct rtc_time rtc_get_time(void);
uint32_t rtc_get_epoch(void);
void rtc_delay_ms(uint32_t ms);

#endif
