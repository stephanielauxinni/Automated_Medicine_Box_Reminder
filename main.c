/*==========================================================================
  AUTOMATED MEDICINE BOX REMINDER
  Board : Black Pill STM32F411CEU6      IDE : Keil uVision (CMSIS only, no HAL)

  PIN CONNECTIONS
  ---------------------------------------------------------------
  LCD 16x2 (4-bit mode)        DS3231 RTC (software I2C)
    RS  -> PA0                   SCL -> PB6
    EN  -> PA1                   SDA -> PB7
    D4  -> PA2                   VCC -> 3.3V , GND -> GND
    D5  -> PA3
    D6  -> PA4                 Buttons (button between 3.3V and pin,
    D7  -> PA5                          10K resistor pin -> GND)
    RW  -> GND                   BTN1 (1 time/day)  -> PB12
    VSS -> GND                   BTN2 (2 times/day) -> PB13
    VDD -> 5V                    BTN3 (3 times/day) -> PB14
    VO  -> pot middle pin        BTN4 (STOP alarm)  -> PB15
    A   -> 5V (via 1K)
    K   -> GND                 Buzzer (+) -> PB0 , (-) -> GND
                               LED anode -> 1K -> PB1 , cathode -> GND
  Onboard LED PC13 (GPIOC) blinks together with the alarm
  Ports used: GPIOA (LCD), GPIOB (RTC, buttons, buzzer, LED), GPIOC (onboard LED)
  ---------------------------------------------------------------
  Reminder times : 08:00 , 14:00 , 20:00
==========================================================================*/

#include "stm32f4xx.h"
#include <stdint.h>

/* ------------------------------------------------------------------
   SETTINGS YOU MAY CHANGE
   ------------------------------------------------------------------ */
#define SET_TIME_ON_BOOT  1      /* 1 = write the time below into DS3231 at every start
                                    Run once with 1, then change to 0 and download again */

/* Time written to the RTC (set 07:59:30 so you can test the alarm in 30 seconds) */
#define INIT_YEAR   26           /* 2026 */
#define INIT_MONTH  12
#define INIT_DATE   8
#define INIT_DOW    2            /* 1..7 */
#define INIT_HOUR   7
#define INIT_MIN    59
#define INIT_SEC    30

#define ALARM_TIMEOUT_MS  300000UL   /* alarm stops by itself after 5 minutes */

/* Reminder times (24 hour format) */
static const uint8_t slotHour[3] = {8, 14, 20};
static const uint8_t slotMin[3]  = {0,  0,  0};

/* ------------------------------------------------------------------
   PIN NAMES
   ------------------------------------------------------------------ */
#define LCD_RS 0
#define LCD_EN 1
#define LCD_D4 2
#define LCD_D5 3
#define LCD_D6 4
#define LCD_D7 5

#define SCL_PIN 6
#define SDA_PIN 7

#define BTN1 12
#define BTN2 13
#define BTN3 14
#define BTN_STOP 15

#define BUZZER_PIN 0
#define LED_PIN    1

/* ------------------------------------------------------------------
   GLOBAL VARIABLES
   ------------------------------------------------------------------ */
volatile uint32_t msTicks = 0;      /* increases every 1 ms (SysTick) */

uint8_t hh, mm, ss, dd, mo, yy;     /* current time from RTC */
uint8_t mode = 3;                   /* 1 = once, 2 = twice, 3 = thrice per day */
uint8_t alarmActive = 0;
uint8_t slotDone[3] = {0, 0, 0};
uint32_t alarmStart = 0;

/* ------------------------------------------------------------------
   TIMING FUNCTIONS
   ------------------------------------------------------------------ */
void SysTick_Handler(void)
{
    msTicks++;
}

void delay_ms(uint32_t ms)
{
    uint32_t start = msTicks;
    while ((msTicks - start) < ms);
}

void dwt_init(void)                 /* cycle counter used for microsecond delay */
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

void delay_us(uint32_t us)
{
    uint32_t start = DWT->CYCCNT;
    uint32_t ticks = us * (SystemCoreClock / 1000000UL);
    while ((DWT->CYCCNT - start) < ticks);
}

/* ------------------------------------------------------------------
   GPIO HELPERS
   ------------------------------------------------------------------ */
void pin_output(GPIO_TypeDef *port, uint8_t pin)
{
    port->MODER &= ~(3U << (pin * 2));
    port->MODER |=  (1U << (pin * 2));
}

void pin_write(GPIO_TypeDef *port, uint8_t pin, uint8_t value)
{
    if (value) port->BSRR = (1U << pin);
    else       port->BSRR = (1U << (pin + 16));
}

uint8_t pin_read(GPIO_TypeDef *port, uint8_t pin)
{
    return (port->IDR >> pin) & 1U;
}

void gpio_init(void)
{
    uint8_t i;

    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN | RCC_AHB1ENR_GPIOCEN;

    /* Onboard LED PC13 (active LOW) = 3rd port, extra status LED */
    pin_output(GPIOC, 13);
    pin_write(GPIOC, 13, 1);            /* 1 = LED off */

    /* LCD pins PA0..PA5 = output */
    for (i = 0; i <= 5; i++) pin_output(GPIOA, i);

    /* Buzzer PB0 and LED PB1 = output */
    pin_output(GPIOB, BUZZER_PIN);
    pin_output(GPIOB, LED_PIN);

    /* Software I2C PB6, PB7 = open-drain output with pull-up */
    pin_output(GPIOB, SCL_PIN);
    pin_output(GPIOB, SDA_PIN);
    GPIOB->OTYPER |= (1U << SCL_PIN) | (1U << SDA_PIN);
    GPIOB->PUPDR  |= (1U << (SCL_PIN * 2)) | (1U << (SDA_PIN * 2));
    pin_write(GPIOB, SCL_PIN, 1);
    pin_write(GPIOB, SDA_PIN, 1);

    /* Buttons PB12..PB15 = input (default mode after reset), external pull-down */
    GPIOB->MODER &= ~((3U << (BTN1 * 2)) | (3U << (BTN2 * 2)) |
                      (3U << (BTN3 * 2)) | (3U << (BTN_STOP * 2)));
}

/* ------------------------------------------------------------------
   LCD 16x2 (4-bit mode)
   ------------------------------------------------------------------ */
void lcd_write4(uint8_t nibble)
{
    pin_write(GPIOA, LCD_D4, nibble & 0x01);
    pin_write(GPIOA, LCD_D5, nibble & 0x02);
    pin_write(GPIOA, LCD_D6, nibble & 0x04);
    pin_write(GPIOA, LCD_D7, nibble & 0x08);

    pin_write(GPIOA, LCD_EN, 1);
    delay_us(2);
    pin_write(GPIOA, LCD_EN, 0);
    delay_us(50);
}

void lcd_send(uint8_t data, uint8_t rs)
{
    pin_write(GPIOA, LCD_RS, rs);
    lcd_write4(data >> 4);
    lcd_write4(data & 0x0F);
}

void lcd_cmd(uint8_t cmd)
{
    lcd_send(cmd, 0);
    if (cmd == 0x01 || cmd == 0x02) delay_ms(3);   /* clear / home are slow */
}

void lcd_init(void)
{
    delay_ms(50);
    pin_write(GPIOA, LCD_RS, 0);
    pin_write(GPIOA, LCD_EN, 0);

    lcd_write4(0x03); delay_ms(5);
    lcd_write4(0x03); delay_us(200);
    lcd_write4(0x03); delay_us(200);
    lcd_write4(0x02);                /* switch to 4-bit mode */

    lcd_cmd(0x28);                   /* 4-bit, 2 lines, 5x8 font */
    lcd_cmd(0x0C);                   /* display on, cursor off   */
    lcd_cmd(0x06);                   /* cursor moves right       */
    lcd_cmd(0x01);                   /* clear                    */
}

/* Print text on row 0 or 1; always fills 16 characters (no flicker) */
void lcd_line(uint8_t row, const char *text)
{
    uint8_t i = 0;
    lcd_cmd(row ? 0xC0 : 0x80);
    while (i < 16)
    {
        if (*text) lcd_send((uint8_t)*text++, 1);
        else       lcd_send(' ', 1);
        i++;
    }
}

void lcd_show(const char *l1, const char *l2)
{
    lcd_line(0, l1);
    lcd_line(1, l2);
}

/* ------------------------------------------------------------------
   SOFTWARE I2C  (SCL = PB6 , SDA = PB7)
   ------------------------------------------------------------------ */
#define I2C_DELAY  5   /* microseconds, about 100 kHz */

void i2c_start(void)
{
    pin_write(GPIOB, SDA_PIN, 1); pin_write(GPIOB, SCL_PIN, 1); delay_us(I2C_DELAY);
    pin_write(GPIOB, SDA_PIN, 0); delay_us(I2C_DELAY);
    pin_write(GPIOB, SCL_PIN, 0); delay_us(I2C_DELAY);
}

void i2c_stop(void)
{
    pin_write(GPIOB, SDA_PIN, 0); delay_us(I2C_DELAY);
    pin_write(GPIOB, SCL_PIN, 1); delay_us(I2C_DELAY);
    pin_write(GPIOB, SDA_PIN, 1); delay_us(I2C_DELAY);
}

/* returns 0 if slave acknowledged */
uint8_t i2c_write(uint8_t data)
{
    uint8_t i, nack;
    for (i = 0; i < 8; i++)
    {
        pin_write(GPIOB, SDA_PIN, data & 0x80);
        data <<= 1;
        delay_us(I2C_DELAY);
        pin_write(GPIOB, SCL_PIN, 1); delay_us(I2C_DELAY);
        pin_write(GPIOB, SCL_PIN, 0); delay_us(I2C_DELAY);
    }
    pin_write(GPIOB, SDA_PIN, 1);               /* release SDA for ACK */
    delay_us(I2C_DELAY);
    pin_write(GPIOB, SCL_PIN, 1); delay_us(I2C_DELAY);
    nack = pin_read(GPIOB, SDA_PIN);
    pin_write(GPIOB, SCL_PIN, 0); delay_us(I2C_DELAY);
    return nack;
}

uint8_t i2c_read(uint8_t sendAck)
{
    uint8_t i, data = 0;
    pin_write(GPIOB, SDA_PIN, 1);               /* release SDA */
    for (i = 0; i < 8; i++)
    {
        data <<= 1;
        delay_us(I2C_DELAY);
        pin_write(GPIOB, SCL_PIN, 1); delay_us(I2C_DELAY);
        if (pin_read(GPIOB, SDA_PIN)) data |= 1;
        pin_write(GPIOB, SCL_PIN, 0);
    }
    pin_write(GPIOB, SDA_PIN, sendAck ? 0 : 1); /* ACK = pull low */
    delay_us(I2C_DELAY);
    pin_write(GPIOB, SCL_PIN, 1); delay_us(I2C_DELAY);
    pin_write(GPIOB, SCL_PIN, 0); delay_us(I2C_DELAY);
    pin_write(GPIOB, SDA_PIN, 1);
    return data;
}

/* ------------------------------------------------------------------
   DS3231 RTC  (address 0x68)
   ------------------------------------------------------------------ */
uint8_t bcd2dec(uint8_t b) { return (uint8_t)(((b >> 4) * 10) + (b & 0x0F)); }
uint8_t dec2bcd(uint8_t d) { return (uint8_t)(((d / 10) << 4) | (d % 10)); }

/* returns 1 = OK, 0 = RTC not found */
uint8_t ds3231_read(void)
{
    uint8_t s, m, h, dow, d, mon, y;

    i2c_start();
    if (i2c_write(0xD0)) { i2c_stop(); return 0; }
    i2c_write(0x00);                    /* start at seconds register */
    i2c_start();                        /* repeated start */
    i2c_write(0xD1);
    s   = i2c_read(1);
    m   = i2c_read(1);
    h   = i2c_read(1);
    dow = i2c_read(1);
    d   = i2c_read(1);
    mon = i2c_read(1);
    y   = i2c_read(0);                  /* last byte -> NACK */
    i2c_stop();
    (void)dow;

    ss = bcd2dec(s & 0x7F);
    mm = bcd2dec(m & 0x7F);
    hh = bcd2dec(h & 0x3F);
    dd = bcd2dec(d & 0x3F);
    mo = bcd2dec(mon & 0x1F);
    yy = bcd2dec(y);
    return 1;
}

void ds3231_set(uint8_t h, uint8_t m, uint8_t s, uint8_t dow, uint8_t d, uint8_t mon, uint8_t y)
{
    i2c_start();
    i2c_write(0xD0);
    i2c_write(0x00);
    i2c_write(dec2bcd(s));
    i2c_write(dec2bcd(m));
    i2c_write(dec2bcd(h));
    i2c_write(dec2bcd(dow));
    i2c_write(dec2bcd(d));
    i2c_write(dec2bcd(mon));
    i2c_write(dec2bcd(y));
    i2c_stop();
}

/* ------------------------------------------------------------------
   BUTTONS (pressed = HIGH)
   ------------------------------------------------------------------ */
uint8_t button_pressed(uint8_t pin)
{
    if (pin_read(GPIOB, pin))
    {
        delay_ms(20);                               /* debounce */
        if (pin_read(GPIOB, pin))
        {
            while (pin_read(GPIOB, pin));           /* wait until released */
            delay_ms(20);
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------
   TEXT HELPERS
   ------------------------------------------------------------------ */
void put2(char *p, uint8_t v)
{
    p[0] = (char)('0' + (v / 10));
    p[1] = (char)('0' + (v % 10));
}

/* ------------------------------------------------------------------
   ALARM OUTPUT (buzzer + LED)
   ------------------------------------------------------------------ */
void outputs(uint8_t on)
{
    pin_write(GPIOB, BUZZER_PIN, on);
    pin_write(GPIOB, LED_PIN, on);
    pin_write(GPIOC, 13, !on);          /* onboard LED is active LOW */
}

uint8_t slot_enabled(uint8_t i)
{
    if (mode == 1) return (i == 0);
    if (mode == 2) return (i == 0 || i == 2);
    return 1;
}

void check_alarm(void)
{
    uint8_t i;
    for (i = 0; i < 3; i++)
    {
        if (!slot_enabled(i)) continue;

        if (hh == slotHour[i] && mm == slotMin[i])
        {
            if (!slotDone[i])            /* trigger once per minute match */
            {
                slotDone[i] = 1;
                alarmActive = 1;
                alarmStart = msTicks;
            }
        }
        else
        {
            slotDone[i] = 0;             /* ready for next day */
        }
    }
}

/* ------------------------------------------------------------------
   MAIN
   ------------------------------------------------------------------ */
int main(void)
{
    char l1[17], l2[17];
    uint8_t screen = 0;
    uint32_t lastScreen = 0, lastRead = 0, lastBlink = 0;
    uint8_t blink = 0;

    SystemCoreClockUpdate();
    SysTick_Config(SystemCoreClock / 1000);   /* 1 ms tick */
    dwt_init();
    gpio_init();
    lcd_init();

    lcd_show("Medicine Box", "Reminder System");
    delay_ms(1500);

#if SET_TIME_ON_BOOT
    ds3231_set(INIT_HOUR, INIT_MIN, INIT_SEC, INIT_DOW, INIT_DATE, INIT_MONTH, INIT_YEAR);
#endif

    if (!ds3231_read())
    {
        lcd_show("RTC not found!", "Check SDA / SCL");
        while (1);
    }

    lcd_show("Reminder set for", "Thrice/day !");
    delay_ms(1200);

    while (1)
    {
        /* ---- read time every 200 ms ---- */
        if ((msTicks - lastRead) >= 200)
        {
            lastRead = msTicks;
            ds3231_read();
            check_alarm();
        }

        /* ---- mode buttons ---- */
        if (button_pressed(BTN1)) { mode = 1; lcd_show("Reminder set for", "Once/day !");   delay_ms(1200); }
        if (button_pressed(BTN2)) { mode = 2; lcd_show("Reminder set for", "Twice/day !");  delay_ms(1200); }
        if (button_pressed(BTN3)) { mode = 3; lcd_show("Reminder set for", "Thrice/day !"); delay_ms(1200); }

        /* ---- stop button ---- */
        if (button_pressed(BTN_STOP) && alarmActive)
        {
            alarmActive = 0;
            outputs(0);
            lcd_show("Take Medicine", "with Warm Water");
            delay_ms(1500);
        }

        /* ---- alarm timeout ---- */
        if (alarmActive && (msTicks - alarmStart) > ALARM_TIMEOUT_MS)
        {
            alarmActive = 0;
            outputs(0);
        }

        if (alarmActive)
        {
            /* beep + blink every 500 ms */
            if ((msTicks - lastBlink) >= 500)
            {
                lastBlink = msTicks;
                blink ^= 1;
                outputs(blink);
            }
            lcd_show("TAKE MEDICINE!", "Press STOP btn");
        }
        else
        {
            outputs(0);

            /* change screen every 2 seconds */
            if ((msTicks - lastScreen) >= 2000)
            {
                lastScreen = msTicks;
                screen++;
                if (screen > 2) screen = 0;
            }

            if (screen == 0)
            {
                lcd_show("Stay Healthy :)", "Get Well Soon :)");
            }
            else if (screen == 1)
            {
                lcd_show("Press Buttons", "for Reminder...!");
            }
            else
            {
                /* "Time: HH:MM:SS"  and  "Date: DD/MM/20YY" */
                l1[0]='T'; l1[1]='i'; l1[2]='m'; l1[3]='e'; l1[4]=':'; l1[5]=' ';
                put2(&l1[6], hh);  l1[8] = ':';
                put2(&l1[9], mm);  l1[11] = ':';
                put2(&l1[12], ss); l1[14] = '\0';

                l2[0]='D'; l2[1]='a'; l2[2]='t'; l2[3]='e'; l2[4]=':'; l2[5]=' ';
                put2(&l2[6], dd);  l2[8] = '/';
                put2(&l2[9], mo);  l2[11] = '/';
                l2[12]='2'; l2[13]='0';
                put2(&l2[14], yy); l2[16] = '\0';

                lcd_show(l1, l2);
            }
        }
    }
}
