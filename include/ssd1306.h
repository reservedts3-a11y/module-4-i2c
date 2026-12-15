// Драйвер OLED-дисплея SSD1306 128x64 по I2C.
// Окремий файл, щоб main.c не знав деталей дисплея — лише викликав функції.
#ifndef SSD1306_H
#define SSD1306_H

#include "stm32f4xx_hal.h"

#define SSD1306_ADDR    (0x3C << 1)   // 7-бітна адреса 0x3C, зсунута для HAL (= 0x78)
#define SSD1306_WIDTH   128           // ширина в пікселях
#define SSD1306_HEIGHT  64            // висота в пікселях

// Запустити дисплей (кроки 3–8 плану). Повертає HAL_OK, якщо дисплей відповів.
HAL_StatusTypeDef SSD1306_Init(I2C_HandleTypeDef *hi2c);

// Малювання йде в буфер у пам'яті STM (1024 байти), а не одразу на екран.
void SSD1306_Clear(void);                                   // очистити буфер (все чорне)
void SSD1306_DrawPixel(uint8_t x, uint8_t y, uint8_t on);   // одна точка
void SSD1306_DrawString(uint8_t x, uint8_t page, const char *s); // текст 5x7, page = рядок 0..7
// Текст, збільшений у scale разів (2 = 10x14 пікселів на символ). y — у пікселях, не в page.
void SSD1306_DrawStringScaled(uint8_t x, uint8_t y, const char *s, uint8_t scale);
// Те саме, але жирним: кожен стовпчик символу малюється двічі, зі зсувом на 1 піксель
void SSD1306_DrawStringBold(uint8_t x, uint8_t y, const char *s, uint8_t scale);
// Прямокутники: рамка і заповнений (для прогресбару)
void SSD1306_DrawRect(uint8_t x, uint8_t y, uint8_t w, uint8_t h);
void SSD1306_FillRect(uint8_t x, uint8_t y, uint8_t w, uint8_t h);

// Відправити весь буфер на екран одним шматком (крок 9 плану).
HAL_StatusTypeDef SSD1306_Update(void);

#endif
