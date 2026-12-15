// Модуль 4.3 — I2C-годинник: STM32F411 + OLED SSD1306 + RTC DS1307.
// Екран у стилі Casio:
//    Sat 14.02.2026        ← дата, звичайний шрифт
//    15:33 59              ← години і хвилини великим жирним, секунди менші
//    [██████░░░░░░░░]      ← прогресбар секунд
//    IRQ 1Hz / polling     ← як STM дізнається про нову секунду
// Нова секунда: переривання від виходу SQ годинника (B0), а без дроту SQ — опитування.
// Світлодіод PC13 міняє стан щосекунди = все працює,
//                 часто блимає = дисплей не відповів.

#include "stm32f4xx_hal.h"
#include "ssd1306.h"
#include "ds1307.h"
#include <stdio.h>

I2C_HandleTypeDef hi2c1;      // "ручка" (handle) шини I2C1 — через неї HAL працює з шиною

// ---------- Тактування ----------
// Працюємо від внутрішнього генератора HSI 16 МГц — найпростіший варіант,
// для I2C на 100 кГц цього з запасом.
static void SystemClock_Config(void)
{
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;       // внутрішній генератор
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.PLL.PLLState = RCC_PLL_NONE;                   // без множника частоти
    HAL_RCC_OscConfig(&osc);

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV1;                // I2C1 сидить на шині APB1 = 16 МГц
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0);
}

// HAL рахує час (HAL_Delay, таймаути I2C) через це переривання кожну 1 мс.
void SysTick_Handler(void)
{
    HAL_IncTick();
}

// ---------- Світлодіод ----------
// На Black Pill синій LED на PC13, і він вмикається НУЛЕМ (active low).
static void LED_Init(void)
{
    __HAL_RCC_GPIOC_CLK_ENABLE();                      // подати такт на порт C

    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_13;
    g.Mode = GPIO_MODE_OUTPUT_PP;                      // звичайний вихід
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOC, &g);

    HAL_GPIO_WritePin(GPIOC, GPIO_PIN_13, GPIO_PIN_SET); // 1 = вимкнено
}

// ---------- I2C ----------
// HAL сам викликає цю функцію всередині HAL_I2C_Init().
// Тут налаштовуємо "залізо": такти і піни.
void HAL_I2C_MspInit(I2C_HandleTypeDef *hi2c)
{
    if (hi2c->Instance == I2C1)
    {
        __HAL_RCC_GPIOB_CLK_ENABLE();                  // такт на порт B (PB6, PB7)

        GPIO_InitTypeDef g = {0};
        g.Pin = GPIO_PIN_6 | GPIO_PIN_7;               // PB6 = SCL, PB7 = SDA
        g.Mode = GPIO_MODE_AF_OD;                      // AF = пін віддано периферії I2C,
                                                       // OD = open-drain: пін вміє лише тягнути до 0
        g.Pull = GPIO_PULLUP;                          // внутрішня підтяжка до 3.3 В (~40 кОм):
                                                       // замір показав, що зовнішньої підтяжки на лініях немає
        g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
        g.Alternate = GPIO_AF4_I2C1;                   // AF4 = функція "I2C1" для PB6/PB7 (з даташиту)
        HAL_GPIO_Init(GPIOB, &g);

        __HAL_RCC_I2C1_CLK_ENABLE();                   // такт на сам модуль I2C1
    }
}

// ---------- Відновлення "завислої" шини ----------
// Буває, що slave застряг посеред байта і тримає SDA = 0
// (наприклад, STM перезапустився під час передачі або відійшов дріт).
// Тоді шина "зайнята" назавжди, і I2C-модуль STM стає в стан BUSY.
// Стандартні ліки (є в специфікації I2C): дати до 9 тактів на SCL —
// slave "дочитає" свій байт і відпустить SDA, — а потім сформувати STOP.
static void I2C_BusRecover(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();

    // Тимчасово робимо PB6/PB7 звичайними пінами (не I2C), щоб керувати ними вручну
    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_6 | GPIO_PIN_7;
    g.Mode = GPIO_MODE_OUTPUT_OD;                      // все одно open-drain: лише тягнемо до 0 або відпускаємо
    g.Pull = GPIO_PULLUP;                              // внутрішня підтяжка, щоб "відпущена" лінія ставала 1
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6 | GPIO_PIN_7, GPIO_PIN_SET); // відпустити обидві лінії
    HAL_GPIO_Init(GPIOB, &g);
    HAL_Delay(1);

    // 9 тактів на SCL (PB6)
    for (int i = 0; i < 9; i++)
    {
        HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_RESET);  // SCL = 0
        HAL_Delay(1);
        HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_SET);    // SCL = 1
        HAL_Delay(1);
    }

    // STOP: SDA піднімається з 0 в 1, поки SCL = 1
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_7, GPIO_PIN_RESET);      // SDA = 0
    HAL_Delay(1);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_6, GPIO_PIN_SET);        // SCL = 1
    HAL_Delay(1);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_7, GPIO_PIN_SET);        // SDA = 1 → STOP
    HAL_Delay(1);
}

static void I2C1_Init(void)
{
    I2C_BusRecover();                                  // 1) звільнити шину від "завислого" slave

    // 2) апаратно скинути сам модуль I2C1 — прибирає "застряглий" прапорець BUSY
    //    (відома особливість STM32F4, описана в errata від ST)
    __HAL_RCC_I2C1_CLK_ENABLE();
    __HAL_RCC_I2C1_FORCE_RESET();
    __HAL_RCC_I2C1_RELEASE_RESET();

    hi2c1.Instance = I2C1;
    hi2c1.Init.ClockSpeed = 100000;                    // 100 кГц — Standard mode.
                                                       // DS1307 більше не вміє, тому шина на 100 кГц
    hi2c1.Init.DutyCycle = I2C_DUTYCYCLE_2;            // важливо лише для 400 кГц
    hi2c1.Init.OwnAddress1 = 0;                        // своя адреса потрібна, лише якщо STM — slave
    hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT; // звичайні 7-бітні адреси
    hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
    hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
    hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;  // дозволяємо slave "притримати" такт
    HAL_I2C_Init(&hi2c1);
}

// ---------- Сигнал "нова секунда" від RTC (SQW 1 Гц) ----------
// DS1307 видає на вихід SQ меандр 1 Гц. Підключаємо його до B0 і ловимо перериванням:
// STM не треба постійно питати RTC "котра година?" — RTC сам "стукає" щосекунди.
// volatile — змінні змінюються в перериванні, компілятор не повинен їх "кешувати".
static volatile uint8_t sqw_tick = 0;      // 1 = прийшов сигнал нової секунди
static volatile uint8_t sqw_seen = 0;      // 1 = переривання працює (дріт SQ підключений)

static void SQW_Init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();

    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_0;                    // B0 ← SQ з плати RTC
    g.Mode = GPIO_MODE_IT_FALLING;         // переривання на спаді 1 → 0
    g.Pull = GPIO_PULLUP;                  // вихід SQ — open-drain, без підтяжки не буде "1"
    HAL_GPIO_Init(GPIOB, &g);

    HAL_NVIC_SetPriority(EXTI0_IRQn, 2, 0);  // EXTI0 = лінія переривань для пінів Px0
    HAL_NVIC_EnableIRQ(EXTI0_IRQn);          // дозволити це переривання в ядрі
}

// Обробник переривання (назва фіксована — з таблиці векторів).
// HAL сам скидає прапорець і викликає HAL_GPIO_EXTI_Callback.
void EXTI0_IRQHandler(void)
{
    HAL_GPIO_EXTI_IRQHandler(GPIO_PIN_0);
}

void HAL_GPIO_EXTI_Callback(uint16_t pin)
{
    if (pin == GPIO_PIN_0)
    {
        // У перериванні — мінімум роботи: лише ставимо прапорці.
        // I2C і малювання тут НЕ робимо: вони довгі, а переривання має бути коротким.
        sqw_tick = 1;
        sqw_seen = 1;
    }
}

// ---------- Годинник ----------
static const char *const WDAY[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

static uint8_t rtc_ok = 0;     // 1 = DS1307 відповідає

// Запустити DS1307. Якщо годинник стояв (немає батарейки / перше ввімкнення) —
// встановити час, коли прошивку було скомпільовано. І ввімкнути SQW 1 Гц.
static void Clock_Init(void)
{
    uint8_t was_stopped;
    rtc_ok = (DS1307_Init(&hi2c1, &was_stopped) == HAL_OK);

    if (rtc_ok && was_stopped)
    {
        DS1307_Time t;
        DS1307_TimeFromBuild(&t);   // відстає на кілька секунд — стільки триває заливка
        DS1307_SetTime(&t);
    }
    if (rtc_ok)
        DS1307_EnableSQW1Hz();
}

// Прочитати поточний час. Повертає 1, якщо вдалося.
static uint8_t Clock_Read(DS1307_Time *t)
{
    rtc_ok = (DS1307_GetTime(t) == HAL_OK);
    return rtc_ok;
}

// Намалювати кадр з часом і датою та відправити його на екран
static void Display_ShowTime(const DS1307_Time *t)
{
    char line[22];                                     // 21 символ у рядку (128 / 6) + '\0'

    SSD1306_Clear();

    if (!rtc_ok)
    {
        SSD1306_DrawString(0, 2, "RTC DS1307 (0x68)");
        SSD1306_DrawString(0, 3, "not responding");
        SSD1306_Update();
        return;
    }

    // 1) Дата зверху: "Sat 14.02.2026" = 14 символів x 6 = 84 пікселі → x = (128 - 84) / 2 = 22
    snprintf(line, sizeof(line), "%s %02u.%02u.%04u",
             WDAY[t->wday % 7], t->day, t->month, t->year);
    SSD1306_DrawString(22, 0, line);                   // page 0 = пікселі 0..7

    // 2) Години і хвилини: шрифт x3 жирний. Символ 18 пікселів, "15:33" ≈ 88 пікселів, висота 21.
    snprintf(line, sizeof(line), "%02u:%02u", t->hour, t->min);
    SSD1306_DrawStringBold(2, 13, line, 3);

    // 3) Секунди: шрифт x2 (висота 14), вирівняні по низу великих цифр: 13 + 21 - 14 = 20
    snprintf(line, sizeof(line), "%02u", t->sec);
    SSD1306_DrawStringScaled(98, 20, line, 2);

    // 4) Прогресбар секунд: рамка на всю ширину, заповнення пропорційно секундам.
    //    Всередині рамки 124 пікселі: 59 с → 124, 30 с → 63, 0 с → 0.
    SSD1306_DrawRect(0, 42, 128, 8);
    SSD1306_FillRect(2, 44, (uint8_t)(t->sec * 124 / 59), 4);

    // 5) Як STM дізнається про нову секунду
    SSD1306_DrawString(0, 7, sqw_seen ? "SQW: IRQ 1Hz" : "SQW: polling");

    SSD1306_Update();
}

int main(void)
{
    HAL_Init();                // базова ініціалізація HAL + SysTick
    HAL_DBGMCU_EnableDBGSleepMode(); // дозволити ST-Link читати пам'ять, поки ядро "спить" у __WFI()
    SystemClock_Config();      // частота ядра 16 МГц
    LED_Init();
    I2C1_Init();
    SQW_Init();

    HAL_Delay(100);            // даємо модулям прокинутись після подачі живлення

    if (SSD1306_Init(&hi2c1) != HAL_OK)
    {
        // Дисплей не відповів — сигналимо частим миганням і далі не йдемо
        while (1)
        {
            HAL_GPIO_TogglePin(GPIOC, GPIO_PIN_13);
            HAL_Delay(100);    // 5 разів на секунду — явно відрізняється від "серцебиття"
        }
    }

    Clock_Init();

    DS1307_Time now = {0};
    uint8_t last_sec = 0xFF;   // 0xFF = "ще нічого не показували"
    uint32_t next_poll = 0;    // коли наступного разу читати RTC (у мілісекундах HAL_GetTick)

    while (1)
    {
        // Якщо модуль I2C "застряг" (BUSY), відновлюємо шину, I2C, дисплей і RTC
        if (__HAL_I2C_GET_FLAG(&hi2c1, I2C_FLAG_BUSY))
        {
            HAL_I2C_DeInit(&hi2c1);
            I2C1_Init();
            SSD1306_Init(&hi2c1);
            Clock_Init();
        }

        // Читаємо RTC, коли: прийшло переривання SQW, або настав час опитування.
        // (int32_t)(a - b) >= 0 — порівняння часу, яке не ламається при переповненні лічильника
        if (sqw_tick || (int32_t)(HAL_GetTick() - next_poll) >= 0)
        {
            sqw_tick = 0;

            if (!Clock_Read(&now))
            {
                Display_ShowTime(&now);                // покаже "not responding"
                HAL_Delay(500);
                Clock_Init();                          // спробувати підключитись знову
                continue;
            }

            if (now.sec != last_sec)
            {
                last_sec = now.sec;
                Display_ShowTime(&now);
                HAL_GPIO_TogglePin(GPIOC, GPIO_PIN_13);  // "серцебиття" — раз на секунду

                // Є SQW → наступна секунда прийде перериванням; опитування — лише запасне (1.5 с).
                // Немає SQW → опитуємо 10 разів на секунду, як раніше.
                next_poll = HAL_GetTick() + (sqw_seen ? 1500 : 100);
            }
            else
            {
                next_poll = HAL_GetTick() + 50;        // секунда ще не змінилась — глянути трохи згодом
            }
        }

        __WFI();   // "спати" до наступного переривання (SysTick кожну 1 мс або SQW) — економія енергії
    }
}
