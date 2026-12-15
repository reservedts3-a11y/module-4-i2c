// Драйвер DS1307. Карта регістрів — даташит DS1307, Table 2 "Timekeeper Registers".
//
//  Адреса | Що                  | Біти
//  0x00   | секунди             | bit7 = CH (Clock Halt: 1 = годинник стоїть), 6..0 = секунди BCD
//  0x01   | хвилини             | BCD
//  0x02   | години              | bit6 = 12/24 (0 = 24-годинний), 5..0 = години BCD
//  0x03   | день тижня          | 1..7 (що означає 1 — вирішуємо ми; у нас 1 = неділя)
//  0x04   | число               | BCD
//  0x05   | місяць              | BCD
//  0x06   | рік                 | BCD, лише дві цифри (00..99)
//  0x07   | керування           | bit4 = SQWE (увімкнути меандр), bits1..0 = RS (частота)
#include "ds1307.h"
#include <string.h>

static I2C_HandleTypeDef *rtc_i2c;

// BCD (Binary-Coded Decimal): кожна десяткова цифра — окремі 4 біти.
// 59 зберігається як 0x59 = 0101 1001: старші 4 біти = 5, молодші = 9.
static uint8_t bcd_to_dec(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
static uint8_t dec_to_bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

// День тижня з дати (алгоритм Сакамото): 0 = неділя ... 6 = субота
static uint8_t day_of_week(uint16_t y, uint8_t m, uint8_t d)
{
    static const uint8_t k[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3)
        y--;
    return (uint8_t)((y + y / 4 - y / 100 + y / 400 + k[m - 1] + d) % 7);
}

HAL_StatusTypeDef DS1307_Init(I2C_HandleTypeDef *hi2c, uint8_t *clock_was_stopped)
{
    rtc_i2c = hi2c;
    *clock_was_stopped = 0;

    if (HAL_I2C_IsDeviceReady(rtc_i2c, DS1307_ADDR, 3, 100) != HAL_OK)
        return HAL_ERROR;                       // DS1307 не відповів на своїй адресі

    // Читаємо регістр 0x00, щоб перевірити біт CH
    uint8_t sec;
    if (HAL_I2C_Mem_Read(rtc_i2c, DS1307_ADDR, 0x00, I2C_MEMADD_SIZE_8BIT, &sec, 1, 100) != HAL_OK)
        return HAL_ERROR;

    if (sec & 0x80)                             // CH = 1 → генератор стоїть, час не йде
    {
        *clock_was_stopped = 1;
        sec &= 0x7F;                            // CH = 0 → запустити генератор (секунди не чіпаємо)
        if (HAL_I2C_Mem_Write(rtc_i2c, DS1307_ADDR, 0x00, I2C_MEMADD_SIZE_8BIT, &sec, 1, 100) != HAL_OK)
            return HAL_ERROR;
    }
    return HAL_OK;
}

HAL_StatusTypeDef DS1307_GetTime(DS1307_Time *t)
{
    uint8_t r[7];

    // Читаємо всі 7 регістрів ОДНІЄЮ передачею (burst read).
    // Важливо: DS1307 "фотографує" час на початку передачі, тому всі поля узгоджені.
    // Якби читали по одному, могли б отримати 12:59 + 13:00 = "13:59".
    if (HAL_I2C_Mem_Read(rtc_i2c, DS1307_ADDR, 0x00, I2C_MEMADD_SIZE_8BIT, r, sizeof(r), 100) != HAL_OK)
        return HAL_ERROR;

    t->sec   = bcd_to_dec(r[0] & 0x7F);         // без біта CH
    t->min   = bcd_to_dec(r[1] & 0x7F);
    t->hour  = bcd_to_dec(r[2] & 0x3F);         // без біта 12/24 (у нас завжди 24-год)
    t->wday  = (uint8_t)((r[3] & 0x07) - 1);    // регістр 1..7 → 0..6
    t->day   = bcd_to_dec(r[4] & 0x3F);
    t->month = bcd_to_dec(r[5] & 0x1F);
    t->year  = (uint16_t)(2000 + bcd_to_dec(r[6]));

    if (t->wday > 6)                            // регістр ще не встановлювали (0) — рахуємо з дати
        t->wday = day_of_week(t->year, t->month, t->day);
    return HAL_OK;
}

HAL_StatusTypeDef DS1307_SetTime(const DS1307_Time *t)
{
    uint8_t r[7];
    r[0] = dec_to_bcd(t->sec) & 0x7F;           // CH = 0 → годинник іде
    r[1] = dec_to_bcd(t->min);
    r[2] = dec_to_bcd(t->hour) & 0x3F;          // bit6 = 0 → 24-годинний режим
    r[3] = (uint8_t)(day_of_week(t->year, t->month, t->day) + 1); // 1..7, 1 = неділя
    r[4] = dec_to_bcd(t->day);
    r[5] = dec_to_bcd(t->month);
    r[6] = dec_to_bcd((uint8_t)(t->year - 2000));

    // Записуємо всі 7 регістрів однією передачею, починаючи з 0x00
    return HAL_I2C_Mem_Write(rtc_i2c, DS1307_ADDR, 0x00, I2C_MEMADD_SIZE_8BIT, r, sizeof(r), 100);
}

HAL_StatusTypeDef DS1307_EnableSQW1Hz(void)
{
    // Регістр 0x07: SQWE = 1 (bit4), RS1:RS0 = 00 → 1 Гц.  0001 0000 = 0x10
    // Інші варіанти RS: 01 = 4096 Гц, 10 = 8192 Гц, 11 = 32768 Гц.
    // Вихід open-drain → потрібна підтяжка (у нас — внутрішня в STM).
    uint8_t ctrl = 0x10;
    return HAL_I2C_Mem_Write(rtc_i2c, DS1307_ADDR, 0x07, I2C_MEMADD_SIZE_8BIT, &ctrl, 1, 100);
}

void DS1307_TimeFromBuild(DS1307_Time *t)
{
    // Компілятор підставляє рядки: __DATE__ = "Dec 15 2026", __TIME__ = "21:36:49"
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *d = __DATE__;
    const char *tm = __TIME__;

    char mon[4] = {d[0], d[1], d[2], 0};
    t->month = (uint8_t)((strstr(months, mon) - months) / 3 + 1);
    t->day   = (uint8_t)((d[4] == ' ' ? 0 : d[4] - '0') * 10 + (d[5] - '0')); // " 5" або "15"
    t->year  = (uint16_t)((d[7] - '0') * 1000 + (d[8] - '0') * 100 + (d[9] - '0') * 10 + (d[10] - '0'));

    t->hour = (uint8_t)((tm[0] - '0') * 10 + (tm[1] - '0'));
    t->min  = (uint8_t)((tm[3] - '0') * 10 + (tm[4] - '0'));
    t->sec  = (uint8_t)((tm[6] - '0') * 10 + (tm[7] - '0'));
    t->wday = day_of_week(t->year, t->month, t->day);
}
