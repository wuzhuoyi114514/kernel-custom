#ifndef HPET_H
#define HPET_H

#include <stdint.h>
#include <stdbool.h>

#define HPET_GCAP_ID   0x000
#define HPET_GEN_CONF  0x010
#define HPET_MAIN_CNT  0x0F0
#define HPET_TIMER0_CONF   0x100
#define HPET_TIMER0_CMP   0x108
#define HPET_TIMER0_FSB   0x110
#define HPET_TIMER1_CONF   0x120
#define HPET_TIMER1_CMP   0x128
#define HPET_TIMER1_FSB   0x130
#define HPET_TIMER2_CONF   0x140
#define HPET_TIMER2_CMP   0x148
#define HPET_TIMER2_FSB   0x150

#define HPET_GCAP_ENABLE_CNF (1ULL << 63)
#define HPET_GCAP_NUM_TIM   0x1F00ULL

#define HPET_TN_ENABLE   (1ULL << 2)
#define HPET_TN_PERIODIC (1ULL << 3)
#define HPET_TN_64BIT    (1ULL << 5)
#define HPET_TN_FSB      (1ULL << 14)
#define HPET_TN_INT_CNF  (1ULL << 9)

#define HPET_TN_INT_ROUTE_SHIFT 9

bool hpet_init(void);
uint64_t hpet_read_counter(void);
void hpet_set_timer(uint32_t timer, uint64_t ticks, uint8_t vector, bool periodic);
void hpet_wait_ns(uint64_t ns);

#endif
