// Модуль 4.2 — I2C на STM32F411 + OLED SSD1306.
// 1) Сканер: перебираємо адреси 1..127 і запам'ятовуємо, хто відповів.
// 2) Запускаємо дисплей за планом (PLAN.md) і виводимо на нього:
//    скільки пристроїв знайдено, їхні адреси і лічильник секунд.
// Світлодіод PC13: блимає 1 раз на секунду = все працює,
//                  часто блимає = дисплей не відповів.

#include "stm32f4xx_hal.h"
#include "ssd1306.h"
#include <stdio.h>

I2C_HandleTypeDef hi2c1;      // "ручка" (handle) шини I2C1 — через неї HAL працює з шиною

// Знайдені адреси. volatile — щоб компілятор не викинув масив,
// і його можна було подивитись у дебагері (вкладка Variables).
volatile uint8_t found_addr[16];
volatile uint8_t found_count = 0;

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

// ---------- Сканер ----------
static void I2C_Scan(void)
{
    found_count = 0;

    for (uint8_t addr = 1; addr < 128; addr++)
    {
        // HAL хоче адресу вже зсунуту вліво на 1 біт (місце під біт R/W).
        // Тому 0x3C передаємо як 0x78 — та сама адреса, просто "8-бітний" запис.
        // IsDeviceReady шле START + адресу і чекає ACK. 2 спроби, таймаут 10 мс.
        if (HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)(addr << 1), 2, 10) == HAL_OK)
        {
            if (found_count < sizeof(found_addr))
            {
                found_addr[found_count] = addr;        // запам'ятовуємо, хто відповів
            }
            found_count++;
        }
    }
}

int main(void)
{
    HAL_Init();                // базова ініціалізація HAL + SysTick
    SystemClock_Config();      // частота ядра 16 МГц
    LED_Init();
    I2C1_Init();

    HAL_Delay(100);            // даємо модулям прокинутись після подачі живлення

    I2C_Scan();                // хто є на шині?

    if (SSD1306_Init(&hi2c1) != HAL_OK)
    {
        // Дисплей не відповів — сигналимо частим миганням і далі не йдемо
        while (1)
        {
            HAL_GPIO_TogglePin(GPIOC, GPIO_PIN_13);
            HAL_Delay(100);    // 5 разів на секунду — явно відрізняється від "серцебиття"
        }
    }

    char line[22];             // 21 символ у рядку (128 / 6) + '\0'
    uint32_t seconds = 0;

    while (1)
    {
        // Якщо модуль I2C "застряг" (BUSY), відновлюємо шину, I2C і дисплей
        if (__HAL_I2C_GET_FLAG(&hi2c1, I2C_FLAG_BUSY))
        {
            HAL_I2C_DeInit(&hi2c1);
            I2C1_Init();
            SSD1306_Init(&hi2c1);
        }

        SSD1306_Clear();                               // малюємо кадр з нуля

        SSD1306_DrawString(0, 0, "STM32F411 + SSD1306"); // page 0 = верхній рядок
        SSD1306_DrawString(0, 1, "-------------------");

        snprintf(line, sizeof(line), "I2C found: %u", found_count);
        SSD1306_DrawString(0, 2, line);

        // Адреси знайдених пристроїв, по 4 в рядок: "0x3C 0x50 ..."
        for (uint8_t i = 0; i < found_count && i < 8; i++)
        {
            snprintf(line, sizeof(line), "0x%02X", found_addr[i]);
            SSD1306_DrawString((i % 4) * 30, 3 + i / 4, line);
        }

        snprintf(line, sizeof(line), "Uptime: %lu s", (unsigned long)seconds);
        SSD1306_DrawString(0, 6, line);

        SSD1306_Update();                              // відправити кадр на екран

        HAL_GPIO_TogglePin(GPIOC, GPIO_PIN_13);        // "серцебиття": LED міняє стан щосекунди
        HAL_Delay(1000);
        seconds++;
    }
}
