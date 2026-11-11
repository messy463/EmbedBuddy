#include "led.h"

static uint8_t s_led_on = 0;

void LED_Init(void)
{
    GPIO_InitTypeDef gpio = {0};

    __HAL_RCC_GPIOC_CLK_ENABLE();

    gpio.Pin = LED_GPIO_PIN;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LED_GPIO_PORT, &gpio);

    LED_Off();
}

void LED_On(void)
{
    /* PC13 低电平点亮 */
    HAL_GPIO_WritePin(LED_GPIO_PORT, LED_GPIO_PIN, GPIO_PIN_RESET);
    s_led_on = 1;
}

void LED_Off(void)
{
    HAL_GPIO_WritePin(LED_GPIO_PORT, LED_GPIO_PIN, GPIO_PIN_SET);
    s_led_on = 0;
}

void LED_Toggle(void)
{
    if (s_led_on) {
        LED_Off();
    } else {
        LED_On();
    }
}

uint8_t LED_IsOn(void)
{
    return s_led_on;
}
