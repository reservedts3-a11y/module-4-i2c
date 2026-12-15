// Драйвер годинника реального часу DS1307 по I2C.
#ifndef DS1307_H
#define DS1307_H

#include "stm32f4xx_hal.h"

#define DS1307_ADDR  (0x68 << 1)   // 7-бітна адреса 0x68, зсунута для HAL (= 0xD0)

// Час і дата у "звичайних" числах (не BCD)
typedef struct
{
    uint8_t  sec;      // 0..59
    uint8_t  min;      // 0..59
    uint8_t  hour;     // 0..23 (24-годинний режим)
    uint8_t  wday;     // день тижня 0..6, 0 = неділя
    uint8_t  day;      // 1..31
    uint8_t  month;    // 1..12
    uint16_t year;     // 2000..2099
} DS1307_Time;

// Перевірити, що DS1307 відповідає, і запустити генератор, якщо він стоїть.
// clock_was_stopped = 1, якщо годинник стояв (не було батарейки) — тоді час треба встановити.
HAL_StatusTypeDef DS1307_Init(I2C_HandleTypeDef *hi2c, uint8_t *clock_was_stopped);

HAL_StatusTypeDef DS1307_GetTime(DS1307_Time *t);         // прочитати час
HAL_StatusTypeDef DS1307_SetTime(const DS1307_Time *t);   // записати час

// Увімкнути на виході SQ (SQW/OUT) меандр 1 Гц — "сигнал нової секунди" для переривання STM
HAL_StatusTypeDef DS1307_EnableSQW1Hz(void);

// Заповнити час з моменту компіляції (__DATE__ / __TIME__) — щоб не вводити руками
void DS1307_TimeFromBuild(DS1307_Time *t);

#endif
