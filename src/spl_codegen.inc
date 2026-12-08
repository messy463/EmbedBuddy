// Included by periph.cpp after Cfg. All application modules use ST SPL V3.5 API.
static std::string spl_pin(const std::string& p) {
    return "GPIO_Pin_" + std::to_string(parse_pin(p).number);
}
static std::string spl_clock(const std::string& p) {
    return std::string("RCC_APB2Periph_GPIO") + parse_pin(p).port;
}
static std::string spl_header(const std::string& guard, const std::string& api) {
    return "#ifndef " + guard + "\n#define " + guard +
           "\n\n#include \"mwb_config.h\"\n\n" + api + "\n#endif /* " + guard + " */\n";
}
static std::string spl_config(const Cfg& c) {
    std::ostringstream o;
    o << "#ifndef MWB_CONFIG_H\n#define MWB_CONFIG_H\n\n"
         "/* STM32F103C8T6 / ST Standard Peripheral Library V3.5.0.\n"
         " * Clock: external 8 MHz crystal, PLL x9 = 72 MHz.\n"
         " * Change pins and application settings here, not in driver source. */\n"
         "#include \"stm32f10x.h\"\n#include <stdint.h>\n\n"
         "#define MWB_PERIOD_MS " << c.period_ms << "U\n";
    auto pin = [&](const char* role, const std::string& p) {
        o << "#define MWB_" << role << "_PORT " << port_macro(parse_pin(p)) << "\n"
          << "#define MWB_" << role << "_PIN " << spl_pin(p) << "\n"
          << "#define MWB_" << role << "_CLOCK " << spl_clock(p) << "\n";
    };
    if (c.led) { pin("LED", c.led_pin); o << "#define MWB_LED_ACTIVE_LOW " << c.led_active_low << "U\n"; }
    if (c.key) {
        PinRef p = parse_pin(c.key_pin); pin("KEY", c.key_pin);
        o << "#define MWB_KEY_EXTI_LINE EXTI_Line" << p.number << "\n"
          << "#define MWB_KEY_PORT_SOURCE GPIO_PortSourceGPIO" << p.port << "\n"
          << "#define MWB_KEY_PIN_SOURCE GPIO_PinSource" << p.number << "\n"
          << "#define MWB_KEY_IRQn " << exti_irq(p) << "\n";
    }
    if (c.uart) {
        pin("UART_TX", c.uart_tx); pin("UART_RX", c.uart_rx);
        o << "#define MWB_UART_INSTANCE " << c.uart_inst << "\n"
          << "#define MWB_UART_IRQn " << usart_irq(c.uart_inst) << "\n"
          << "#define MWB_UART_BAUD " << c.baudrate << "U\n";
    }
    if (c.timer) o << "#define MWB_TICK_INSTANCE " << c.timer_inst << "\n"
        << "#define MWB_TICK_IRQn " << timer_irq(c.timer_inst) << "\n"
        << "#define MWB_TICK_PRESCALER " << c.timer_psc << "U\n"
        << "#define MWB_TICK_PERIOD " << c.timer_arr << "U\n";
    if (c.pwm) {
        pin("PWM", c.pwm_pin);
        o << "#define MWB_PWM_INSTANCE " << c.pwm_inst << "\n"
          << "#define MWB_PWM_CHANNEL " << c.pwm_channel << "U\n"
          << "#define MWB_PWM_PRESCALER " << c.pwm_psc << "U\n"
          << "#define MWB_PWM_PERIOD " << c.pwm_arr << "U\n"
          << "#define MWB_PWM_DUTY_PCT " << c.pwm_duty << "U\n";
    }
    if (c.dht) pin("DHT", c.dht_pin);
    if (c.buzzer) pin("BUZZER", c.buzzer_pin);
    o << "\n#endif /* MWB_CONFIG_H */\n";
    return o.str();
}

static std::string spl_board_c() {
    return R"C(/* board.c - 72 MHz clock, 1 ms tick and bounded microsecond delays. */
#include "board.h"

static volatile uint32_t s_milliseconds;

void Board_Init(void)
{
    uint32_t timeout;
    RCC_DeInit();
    RCC_HSEConfig(RCC_HSE_ON);
    if (RCC_WaitForHSEStartUp() != SUCCESS) {
        Error_Handler(); /* Check external 8 MHz crystal / HSE_VALUE. */
    }
    FLASH_PrefetchBufferCmd(FLASH_PrefetchBuffer_Enable);
    FLASH_SetLatency(FLASH_Latency_2);
    RCC_HCLKConfig(RCC_SYSCLK_Div1);
    RCC_PCLK1Config(RCC_HCLK_Div2);
    RCC_PCLK2Config(RCC_HCLK_Div1);
    RCC_PLLConfig(RCC_PLLSource_HSE_Div1, RCC_PLLMul_9);
    RCC_PLLCmd(ENABLE);
    timeout = 1000000U;
    while (RCC_GetFlagStatus(RCC_FLAG_PLLRDY) == RESET) {
        if (--timeout == 0U) { Error_Handler(); }
    }
    RCC_SYSCLKConfig(RCC_SYSCLKSource_PLLCLK);
    timeout = 1000000U;
    while (RCC_GetSYSCLKSource() != 0x08U) {
        if (--timeout == 0U) { Error_Handler(); }
    }
    SystemCoreClockUpdate();
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_2);
    if (SysTick_Config(SystemCoreClock / 1000U) != 0U) { Error_Handler(); }
    NVIC_SetPriority(SysTick_IRQn, 0U);
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO, ENABLE);
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_JTAGDisable, ENABLE); /* Keep SWD. */
}

void SysTick_Handler(void)
{
    ++s_milliseconds;
}

uint32_t Board_GetMs(void)
{
    return s_milliseconds;
}

void Board_DelayMs(uint32_t milliseconds)
{
    const uint32_t start = Board_GetMs();
    while ((uint32_t)(Board_GetMs() - start) < milliseconds) { }
}

void Board_DelayUs(uint32_t microseconds)
{
    const uint32_t start = DWT->CYCCNT;
    const uint32_t cycles = microseconds * (SystemCoreClock / 1000000U);
    while ((uint32_t)(DWT->CYCCNT - start) < cycles) { }
}

void Error_Handler(void)
{
    __disable_irq();
    while (1) { } /* Place a debugger breakpoint here. */
}
)C";
}

static std::string spl_led_c() {
    return R"C(/* bsp_led.c - active level is a board configuration, not application logic. */
#include "bsp_led.h"

static uint8_t s_led_on;

void MWB_LED_Write(uint8_t on)
{
    s_led_on = on ? 1U : 0U;
    GPIO_WriteBit(MWB_LED_PORT, MWB_LED_PIN,
        (s_led_on ^ MWB_LED_ACTIVE_LOW) ? Bit_SET : Bit_RESET);
}

void MWB_LED_Init(void)
{
    GPIO_InitTypeDef gpio;
    RCC_APB2PeriphClockCmd(MWB_LED_CLOCK, ENABLE);
    MWB_LED_Write(0U); /* Set output latch before switching pin mode. */
    GPIO_StructInit(&gpio);
    gpio.GPIO_Pin = MWB_LED_PIN;
    gpio.GPIO_Mode = GPIO_Mode_Out_PP;
    gpio.GPIO_Speed = GPIO_Speed_2MHz;
    GPIO_Init(MWB_LED_PORT, &gpio);
}

void MWB_LED_Toggle(void) { MWB_LED_Write((uint8_t)!s_led_on); }
uint8_t MWB_LED_IsOn(void) { return s_led_on; }
)C";
}

static std::string spl_key_c(const Cfg& c) {
    std::ostringstream o;
    o << "/* bsp_key.c - active-high key, 20 ms stable debounce; no delays in IRQ. */\n"
         "#include \"bsp_key.h\"\n#include \"board.h\"\n\n"
         "static uint8_t s_raw, s_stable;\nstatic uint32_t s_changed_at;\n";
    if (c.exti) o << "static volatile uint8_t s_edge;\n";
    o << "\nvoid MWB_KEY_Init(void)\n{\n    GPIO_InitTypeDef gpio;\n";
    if (c.exti) o << "    EXTI_InitTypeDef exti;\n    NVIC_InitTypeDef irq;\n";
    o << "    RCC_APB2PeriphClockCmd(MWB_KEY_CLOCK | RCC_APB2Periph_AFIO, ENABLE);\n"
         "    GPIO_StructInit(&gpio);\n    gpio.GPIO_Pin = MWB_KEY_PIN;\n"
         "    gpio.GPIO_Mode = GPIO_Mode_IPD;\n    GPIO_Init(MWB_KEY_PORT, &gpio);\n";
    if (c.exti) o << R"C(    GPIO_EXTILineConfig(MWB_KEY_PORT_SOURCE, MWB_KEY_PIN_SOURCE);
    EXTI_ClearITPendingBit(MWB_KEY_EXTI_LINE);
    EXTI_StructInit(&exti);
    exti.EXTI_Line = MWB_KEY_EXTI_LINE;
    exti.EXTI_Mode = EXTI_Mode_Interrupt;
    exti.EXTI_Trigger = EXTI_Trigger_Rising;
    exti.EXTI_LineCmd = ENABLE;
    EXTI_Init(&exti);
    irq.NVIC_IRQChannel = MWB_KEY_IRQn;
    irq.NVIC_IRQChannelPreemptionPriority = 2U;
    irq.NVIC_IRQChannelSubPriority = 0U;
    irq.NVIC_IRQChannelCmd = ENABLE;
    NVIC_Init(&irq);
)C";
    o << "    s_raw = MWB_KEY_IsPressed();\n    s_stable = s_raw;\n"
         "    s_changed_at = Board_GetMs();\n}\n\n"
         "uint8_t MWB_KEY_IsPressed(void)\n{\n"
         "    return GPIO_ReadInputDataBit(MWB_KEY_PORT, MWB_KEY_PIN) ? 1U : 0U;\n}\n\n"
         "static void MWB_KEY_Debounce(void)\n{\n"
         "    uint8_t raw = MWB_KEY_IsPressed();\n    uint32_t now = Board_GetMs();\n";
    if (c.exti) o << "    if (s_edge) { s_edge = 0U; } /* IRQ only wakes foreground processing. */\n";
    o << "    if (raw != s_raw) { s_raw = raw; s_changed_at = now; }\n"
         "    if (s_raw != s_stable && (uint32_t)(now - s_changed_at) >= 20U) { s_stable = s_raw; }\n"
         "}\n\n"
         "uint8_t MWB_KEY_Process(void)\n{\n"
         "    uint8_t before = s_stable;\n    MWB_KEY_Debounce();\n"
         "    return s_stable != before ? s_stable : 0U;\n}\n\n"
         "uint8_t MWB_KEY_Level(void)\n{\n    MWB_KEY_Debounce();\n    return s_stable;\n}\n";
    if (c.exti) o << "\nvoid " << exti_irq_handler(parse_pin(c.key_pin)) << R"C((void)
{
    if (EXTI_GetITStatus(MWB_KEY_EXTI_LINE) != RESET) {
        EXTI_ClearITPendingBit(MWB_KEY_EXTI_LINE);
        s_edge = 1U;
    }
}
)C";
    return o.str();
}

static std::string spl_uart_c(const Cfg& c) {
    std::ostringstream o;
    o << "/* bsp_usart.c - 8N1 UART, RX ring buffer, bounded foreground transmit. */\n"
         "#include \"bsp_usart.h\"\n#include \"board.h\"\n"
         "#include <stdarg.h>\n#include <stdio.h>\n\n"
         "static uint8_t s_rx[64];\nstatic volatile uint8_t s_head, s_tail;\n\n"
         "void MWB_USART_Init(void)\n{\n    GPIO_InitTypeDef gpio;\n"
         "    USART_InitTypeDef uart;\n    NVIC_InitTypeDef irq;\n"
         "    RCC_APB2PeriphClockCmd(MWB_UART_TX_CLOCK | MWB_UART_RX_CLOCK, ENABLE);\n";
    o << "    " << (c.uart_inst == "USART1" ? "RCC_APB2PeriphClockCmd(RCC_APB2Periph_USART1" : "RCC_APB1PeriphClockCmd(RCC_APB1Periph_" + c.uart_inst) << ", ENABLE);\n";
    o << R"C(    GPIO_StructInit(&gpio);
    gpio.GPIO_Pin = MWB_UART_TX_PIN;
    gpio.GPIO_Mode = GPIO_Mode_AF_PP;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(MWB_UART_TX_PORT, &gpio);
    gpio.GPIO_Pin = MWB_UART_RX_PIN;
    gpio.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(MWB_UART_RX_PORT, &gpio);
    USART_StructInit(&uart);
    uart.USART_BaudRate = MWB_UART_BAUD;
    uart.USART_Mode = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(MWB_UART_INSTANCE, &uart);
    USART_ITConfig(MWB_UART_INSTANCE, USART_IT_RXNE, ENABLE);
    irq.NVIC_IRQChannel = MWB_UART_IRQn;
    irq.NVIC_IRQChannelPreemptionPriority = 1U;
    irq.NVIC_IRQChannelSubPriority = 0U;
    irq.NVIC_IRQChannelCmd = ENABLE;
    NVIC_Init(&irq);
    USART_Cmd(MWB_UART_INSTANCE, ENABLE);
}

void MWB_USART_Send(const char *text)
{
    if (text == 0) { return; }
    while (*text != '\0') {
        uint32_t start = Board_GetMs();
        while (USART_GetFlagStatus(MWB_UART_INSTANCE, USART_FLAG_TXE) == RESET) {
            if ((uint32_t)(Board_GetMs() - start) > 100U) { return; }
        }
        USART_SendData(MWB_UART_INSTANCE, (uint8_t)*text++);
    }
}

void MWB_USART_Printf(const char *format, ...)
{
    char buffer[128];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    buffer[sizeof(buffer) - 1U] = '\0';
    MWB_USART_Send(buffer);
}

uint8_t MWB_USART_TryRead(uint8_t *byte)
{
    if (byte == 0 || s_head == s_tail) { return 0U; }
    *byte = s_rx[s_tail];
    s_tail = (uint8_t)((s_tail + 1U) & 63U);
    return 1U;
}
)C";
    o << "\nvoid " << usart_irq_handler(c.uart_inst) << R"C((void)
{
    uint32_t status = MWB_UART_INSTANCE->SR;
    if ((status & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE)) != 0U) {
        /* Reading SR followed by DR also clears overrun/framing/noise flags. */
        uint8_t byte = (uint8_t)USART_ReceiveData(MWB_UART_INSTANCE);
        uint8_t next = (uint8_t)((s_head + 1U) & 63U);
        if ((status & (USART_SR_ORE | USART_SR_FE | USART_SR_NE)) == 0U && next != s_tail) {
            s_rx[s_head] = byte;
            s_head = next;
        } /* Full buffer: drop newest byte, never overwrite unread data. */
    }
}
)C";
    return o.str();
}

static std::string spl_timer_c(const Cfg& c) {
    std::ostringstream o;
    o << "/* bsp_timer.c - TIM update IRQ produces foreground events only. */\n"
         "#include \"bsp_timer.h\"\n\nstatic volatile uint8_t s_pending;\n"
         "static volatile uint32_t s_elapsed_ms;\n\n"
         "void MWB_Timer_Init(void)\n{\n    TIM_TimeBaseInitTypeDef timer;\n"
         "    NVIC_InitTypeDef irq;\n    RCC_APB1PeriphClockCmd(RCC_APB1Periph_" << c.timer_inst << ", ENABLE);\n";
    o << R"C(    TIM_TimeBaseStructInit(&timer);
    timer.TIM_Prescaler = MWB_TICK_PRESCALER;
    timer.TIM_Period = MWB_TICK_PERIOD;
    timer.TIM_CounterMode = TIM_CounterMode_Up;
    TIM_TimeBaseInit(MWB_TICK_INSTANCE, &timer);
    TIM_ClearITPendingBit(MWB_TICK_INSTANCE, TIM_IT_Update);
    TIM_ITConfig(MWB_TICK_INSTANCE, TIM_IT_Update, ENABLE);
    irq.NVIC_IRQChannel = MWB_TICK_IRQn;
    irq.NVIC_IRQChannelPreemptionPriority = 2U;
    irq.NVIC_IRQChannelSubPriority = 1U;
    irq.NVIC_IRQChannelCmd = ENABLE;
    NVIC_Init(&irq);
    TIM_Cmd(MWB_TICK_INSTANCE, ENABLE);
}

uint8_t MWB_Timer_TakeFlag(void)
{
    uint32_t mask = __get_PRIMASK();
    uint8_t pending;
    __disable_irq();
    pending = s_pending;
    s_pending = 0U;
    __set_PRIMASK(mask);
    return pending;
}

uint32_t MWB_Timer_GetMs(void) { return s_elapsed_ms; }
)C";
    o << "\nvoid " << timer_irq_handler(c.timer_inst) << R"C((void)
{
    if (TIM_GetITStatus(MWB_TICK_INSTANCE, TIM_IT_Update) != RESET) {
        TIM_ClearITPendingBit(MWB_TICK_INSTANCE, TIM_IT_Update);
        s_pending = 1U; /* Multiple unprocessed periods are coalesced. */
        s_elapsed_ms += MWB_PERIOD_MS;
    }
}
)C";
    return o.str();
}

static std::string spl_pwm_c(const Cfg& c) {
    std::ostringstream o;
    o << "/* bsp_pwm.c - dedicated timer, PWM1 active high. */\n#include \"bsp_pwm.h\"\n\n"
         "void MWB_PWM_Init(void)\n{\n    GPIO_InitTypeDef gpio;\n"
         "    TIM_TimeBaseInitTypeDef timer;\n    TIM_OCInitTypeDef output;\n"
         "    RCC_APB2PeriphClockCmd(MWB_PWM_CLOCK, ENABLE);\n"
         "    RCC_APB1PeriphClockCmd(RCC_APB1Periph_" << c.pwm_inst << ", ENABLE);\n";
    o << R"C(    GPIO_StructInit(&gpio);
    gpio.GPIO_Pin = MWB_PWM_PIN;
    gpio.GPIO_Mode = GPIO_Mode_AF_PP;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(MWB_PWM_PORT, &gpio);
    TIM_TimeBaseStructInit(&timer);
    timer.TIM_Prescaler = MWB_PWM_PRESCALER;
    timer.TIM_Period = MWB_PWM_PERIOD;
    TIM_TimeBaseInit(MWB_PWM_INSTANCE, &timer);
    TIM_OCStructInit(&output);
    output.TIM_OCMode = TIM_OCMode_PWM1;
    output.TIM_OutputState = TIM_OutputState_Enable;
    output.TIM_Pulse = ((MWB_PWM_PERIOD + 1U) * MWB_PWM_DUTY_PCT) / 100U;
    output.TIM_OCPolarity = TIM_OCPolarity_High;
)C";
    o << "    TIM_OC" << c.pwm_channel << "Init(MWB_PWM_INSTANCE, &output);\n"
      << "    TIM_OC" << c.pwm_channel << "PreloadConfig(MWB_PWM_INSTANCE, TIM_OCPreload_Enable);\n"
         "    TIM_ARRPreloadConfig(MWB_PWM_INSTANCE, ENABLE);\n"
         "    TIM_Cmd(MWB_PWM_INSTANCE, ENABLE);\n}\n\n"
         "void MWB_PWM_SetDuty(uint8_t percent)\n{\n"
         "    if (percent > 100U) { percent = 100U; }\n"
         "    TIM_SetCompare" << c.pwm_channel << "(MWB_PWM_INSTANCE, ((MWB_PWM_PERIOD + 1U) * percent) / 100U);\n}\n";
    return o.str();
}

static std::string spl_dht_c() {
    return R"C(/* bsp_dht11.c - bounded single-wire reads; no fabricated success on timeout. */
#include "bsp_dht11.h"
#include "board.h"

static void SetMode(GPIOMode_TypeDef mode)
{
    GPIO_InitTypeDef gpio;
    GPIO_StructInit(&gpio);
    gpio.GPIO_Pin = MWB_DHT_PIN;
    gpio.GPIO_Mode = mode;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(MWB_DHT_PORT, &gpio);
}

static uint8_t WaitLevel(uint8_t level, uint32_t timeout_us)
{
    const uint32_t start = DWT->CYCCNT;
    const uint32_t timeout = timeout_us * (SystemCoreClock / 1000000U);
    while (GPIO_ReadInputDataBit(MWB_DHT_PORT, MWB_DHT_PIN) != level) {
        if ((uint32_t)(DWT->CYCCNT - start) >= timeout) { return 0U; }
    }
    return 1U;
}

void MWB_DHT11_Init(void)
{
    RCC_APB2PeriphClockCmd(MWB_DHT_CLOCK, ENABLE);
    GPIO_SetBits(MWB_DHT_PORT, MWB_DHT_PIN);
    SetMode(GPIO_Mode_Out_OD); /* External 4.7k pull-up to 3.3 V required. */
}

uint8_t MWB_DHT11_Read(MWB_DHT11_Data *data)
{
    uint8_t bytes[5] = {0U};
    uint8_t i, bit, ok = 1U;
    uint32_t mask;
    if (data == 0) { return 0U; }
    SetMode(GPIO_Mode_Out_OD);
    GPIO_ResetBits(MWB_DHT_PORT, MWB_DHT_PIN);
    Board_DelayMs(20U);
    mask = __get_PRIMASK();
    __disable_irq(); /* Protect ~4 ms pulse timing; do not call from ISR. */
    GPIO_SetBits(MWB_DHT_PORT, MWB_DHT_PIN);
    Board_DelayUs(20U);
    SetMode(GPIO_Mode_IPU);
    if (!WaitLevel(0U, 100U) || !WaitLevel(1U, 100U) || !WaitLevel(0U, 100U)) {
        ok = 0U;
    }
    for (i = 0U; i < 5U && ok; ++i) {
        for (bit = 0U; bit < 8U; ++bit) {
            if (!WaitLevel(1U, 100U)) { ok = 0U; break; }
            Board_DelayUs(40U);
            bytes[i] = (uint8_t)((bytes[i] << 1U) | GPIO_ReadInputDataBit(MWB_DHT_PORT, MWB_DHT_PIN));
            if (!WaitLevel(0U, 100U)) { ok = 0U; break; }
        }
    }
    __set_PRIMASK(mask);
    if (!ok || (uint8_t)(bytes[0] + bytes[1] + bytes[2] + bytes[3]) != bytes[4]) { return 0U; }
    data->humidity_integer = bytes[0]; data->humidity_decimal = bytes[1];
    data->temperature_integer = bytes[2]; data->temperature_decimal = bytes[3];
    return 1U;
}
)C";
}

static std::string spl_buzzer_c() {
    return R"C(/* bsp_buzzer.c - active buzzer via transistor; GPIO must not drive the load directly. */
#include "bsp_buzzer.h"

void MWB_Buzzer_Init(void)
{
    GPIO_InitTypeDef gpio;
    RCC_APB2PeriphClockCmd(MWB_BUZZER_CLOCK, ENABLE);
    GPIO_ResetBits(MWB_BUZZER_PORT, MWB_BUZZER_PIN);
    GPIO_StructInit(&gpio);
    gpio.GPIO_Pin = MWB_BUZZER_PIN;
    gpio.GPIO_Mode = GPIO_Mode_Out_PP;
    gpio.GPIO_Speed = GPIO_Speed_2MHz;
    GPIO_Init(MWB_BUZZER_PORT, &gpio);
}

void MWB_Buzzer_Write(uint8_t on)
{
    GPIO_WriteBit(MWB_BUZZER_PORT, MWB_BUZZER_PIN, on ? Bit_SET : Bit_RESET);
}
)C";
}

static std::string spl_main(const Cfg& c) {
    std::ostringstream o;
    o << "/* main.c - application logic; hardware access lives in independent BSP drivers. */\n"
         "#include \"mwb_periph.h\"\n\nvoid MWB_App_OnKeyPress(void)\n{\n";
    if (c.key && c.led && c.logic != "key_hold") o << "    MWB_LED_Toggle();\n";
    if (c.key && c.uart) {
        if (c.led) o << "    MWB_USART_Printf(\"[KEY] LED = %s\\r\\n\", MWB_LED_IsOn() ? \"ON\" : \"OFF\");\n";
        else o << "    MWB_USART_Send(\"[KEY] pressed\\r\\n\");\n";
    }
    o << "}\n\nvoid MWB_App_OnTimer(void)\n{\n";
    if (c.timer && c.led && c.logic == "timer_blink") o << "    MWB_LED_Toggle();\n";
    o << "}\n\nint main(void)\n{\n    Board_Init();\n    MWB_Periph_Init();\n";
    if (c.dht) o << "    Board_DelayMs(1500U); /* Sensor power-on stabilization. */\n";
    if (c.uart) o << "    MWB_USART_Send(\"[MWB] SPL firmware ready\\r\\n\");\n";
    o << "\n    while (1) {\n        MWB_Periph_Process();\n";
    if (c.dht) {
        o << "        MWB_DHT11_Data data;\n        if (MWB_DHT11_Read(&data)) {\n"
             "            float temperature = data.temperature_integer + data.temperature_decimal * 0.1f;\n";
        if (c.uart) {
            o << "            MWB_USART_Printf(\"T:%u.%uC H:%u.%u%%\\r\\n\",\n"
                 "                data.temperature_integer, data.temperature_decimal,\n"
                 "                data.humidity_integer, data.humidity_decimal);\n";
        }
        if (c.buzzer) o << "            MWB_Buzzer_Write(temperature > " << c.threshold << ");\n";
        else o << "            (void)temperature;\n";
        o << "        } else {\n";
        if (c.uart) o << "            MWB_USART_Send(\"DHT11 read failed\\r\\n\");\n";
        else if (c.buzzer) o << "            MWB_Buzzer_Write(0U); /* Explicit output on read failure. */\n";
        o << "            /* Inspect pull-up, wiring and power; do not use stale data. */\n        }\n        Board_DelayMs(2000U);\n";
    } else if (c.logic == "buzzer_drive" && c.buzzer) {
        o << "        MWB_Buzzer_Write(1U);\n        Board_DelayMs(200U);\n"
             "        MWB_Buzzer_Write(0U);\n        Board_DelayMs(MWB_PERIOD_MS);\n";
    } else if (c.logic == "usart_periodic" && c.uart) {
        o << "        static uint32_t previous;\n"
             "        if ((uint32_t)(Board_GetMs() - previous) >= MWB_PERIOD_MS) {\n"
             "            previous = Board_GetMs();\n"
             "            MWB_USART_Send(\"" << c.serial_text << "\\r\\n\");\n        }\n";
    } else if (c.logic == "blink" && c.led && !c.timer) {
        o << "        static uint32_t previous;\n        if ((uint32_t)(Board_GetMs() - previous) >= MWB_PERIOD_MS) {\n"
             "            previous = Board_GetMs();\n            MWB_LED_Toggle();\n        }\n";
    } else if (c.logic == "pwm_sweep" && c.pwm) {
        o << "        static uint32_t previous;\n        static uint8_t duty;\n        static int8_t direction = 1;\n"
             "        if ((uint32_t)(Board_GetMs() - previous) >= 20U) {\n"
             "            previous = Board_GetMs();\n            MWB_PWM_SetDuty(duty);\n"
             "            if (duty == 100U) { direction = -1; }\n"
             "            if (duty == 0U) { direction = 1; }\n            duty = (uint8_t)(duty + direction);\n        }\n";
    } else if (c.uart && !c.led && !c.key) {
        o << "        uint8_t byte;\n        if (MWB_USART_TryRead(&byte)) { MWB_USART_Printf(\"RX: %c\\r\\n\", byte); }\n";
    }
    o << "    }\n}\n";
    return o.str();
}

static std::set<std::string> spl_driver_dependencies(const std::map<std::string,std::string>& files) {
    std::set<std::string> drivers={"gpio","rcc","flash","exti","usart","tim"};
    for (const auto& module : std::vector<std::pair<std::string,std::string>>{
        {"adc","ADC_"},{"dma","DMA_"},{"i2c","I2C_"},{"spi","SPI_"},{"can","CAN_"},
        {"pwr","PWR_"},{"bkp","BKP_"},{"rtc","RTC_"},{"crc","CRC_"},
        {"iwdg","IWDG_"},{"wwdg","WWDG_"},{"dac","DAC_"}}) {
        for (const auto& file : files) {
            if (file.first.size()<2 || (file.first.substr(file.first.size()-2)!=".c" &&
                file.first.substr(file.first.size()-2)!=".h")) continue;
            if (file.second.find(module.second)!=std::string::npos ||
                file.second.find("stm32f10x_"+module.first+".h")!=std::string::npos)
                drivers.insert(module.first);
        }
    }
    return drivers;
}

static std::string spl_keil(const std::map<std::string, std::string>& files) {
    std::ostringstream o;
    o << R"XML(<?xml version="1.0" encoding="UTF-8"?>
<Project xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xsi:noNamespaceSchemaLocation="project_projx.xsd">
  <SchemaVersion>2.1</SchemaVersion><Header>MiniEmbedBuddy STM32F103 SPL</Header>
  <Targets><Target><TargetName>STM32F103C8T6_SPL</TargetName>
    <ToolsetNumber>0x4</ToolsetNumber><ToolsetName>ARM-ADS</ToolsetName>
    <TargetOption><TargetCommonOption>
      <Device>STM32F103C8</Device><Vendor>STMicroelectronics</Vendor>
      <Cpu>IRAM(0x20000000,0x5000) IROM(0x08000000,0x10000) CLOCK(8000000) CPUTYPE("Cortex-M3")</Cpu>
      <OutputDirectory>.\Objects\</OutputDirectory><OutputName>MiniEmbedBuddy</OutputName>
      <CreateExecutable>1</CreateExecutable><CreateHexFile>1</CreateHexFile><DebugInformation>1</DebugInformation>
      <ListingPath>.\Listings\</ListingPath>
    </TargetCommonOption><TargetArmAds><ArmAdsMisc>
      <AdsCpuType>"Cortex-M3"</AdsCpuType><mOS>0</mOS><uocRom>0</uocRom><uocRam>0</uocRam>
      <hadIROM>1</hadIROM><hadIRAM>1</hadIRAM><hadXRAM>0</hadXRAM><uocXRam>0</uocXRam>
      <hadIRAM2>0</hadIRAM2><hadIROM2>0</hadIROM2><StupSel>8</StupSel><useUlib>0</useUlib>
      <EndSel>0</EndSel><RoSelD>3</RoSelD><RwSelD>3</RwSelD><CodeSel>0</CodeSel>
      <Ir1Chk>1</Ir1Chk><Im1Chk>1</Im1Chk><OnChipMemories>
      <IRAM><Type>0</Type><StartAddress>0x20000000</StartAddress><Size>0x5000</Size></IRAM>
      <IROM><Type>1</Type><StartAddress>0x08000000</StartAddress><Size>0x10000</Size></IROM>
    </OnChipMemories></ArmAdsMisc><Cads>
      <interw>1</interw><Optim>1</Optim><oTime>0</oTime><SplitLS>0</SplitLS><OneElfS>1</OneElfS>
      <Strict>0</Strict><EnumInt>0</EnumInt><PlainCh>0</PlainCh><Ropi>0</Ropi><Rwpi>0</Rwpi>
      <wLevel>2</wLevel><uThumb>0</uThumb><uSurpInc>0</uSurpInc><uC99>1</uC99><uGnu>0</uGnu>
      <useXO>0</useXO><v6Lang>0</v6Lang><v6LangP>0</v6LangP><vShortEn>0</vShortEn><vShortWch>0</vShortWch>
      <v6Lto>0</v6Lto><v6WtE>0</v6WtE><v6Rtti>0</v6Rtti><VariousControls><MiscControls></MiscControls>
      <Define>USE_STDPERIPH_DRIVER,STM32F10X_MD,HSE_VALUE=8000000</Define>
      <Undefine></Undefine>
      <IncludePath>..\Core\Inc;..\Libraries\CMSIS\CM3\CoreSupport;..\Libraries\CMSIS\CM3\DeviceSupport\ST\STM32F10x;..\Libraries\STM32F10x_StdPeriph_Driver\inc</IncludePath>
    </VariousControls></Cads><Aads>
      <interw>1</interw><Ropi>0</Ropi><Rwpi>0</Rwpi><thumb>0</thumb><SplitLS>0</SplitLS><SwStkChk>0</SwStkChk>
      <NoWarn>0</NoWarn><uSurpInc>0</uSurpInc><useXO>0</useXO><ClangAsOpt>1</ClangAsOpt>
      <VariousControls><MiscControls></MiscControls><Define></Define><Undefine></Undefine><IncludePath></IncludePath></VariousControls>
    </Aads><LDads><umfTarg>0</umfTarg><Ropi>0</Ropi><Rwpi>0</Rwpi><noStLib>0</noStLib><RepFail>1</RepFail><useFile>1</useFile>
      <TextAddressRange>0x08000000</TextAddressRange><DataAddressRange>0x20000000</DataAddressRange><pXoBase></pXoBase>
      <ScatterFile>.\stm32f103c8.sct</ScatterFile><IncludeLibs></IncludeLibs><IncludeLibsPath></IncludeLibsPath>
      <Misc></Misc><LinkerInputFile></LinkerInputFile><DisabledWarnings></DisabledWarnings>
    </LDads></TargetArmAds></TargetOption>
    <Groups><Group><GroupName>Application and BSP</GroupName><Files>
)XML";
    auto file = [&](std::string path, int type) {
        std::string name = path.substr(path.find_last_of('/') + 1);
        std::replace(path.begin(), path.end(), '/', '\\');
        o << "<File><FileName>" << name << "</FileName><FileType>" << type << "</FileType><FilePath>..\\" << path << "</FilePath></File>\n";
    };
    for (const auto& f : files) if (f.first.size() > 2 && f.first.substr(f.first.size() - 2) == ".c") file(f.first, 1);
    o << "</Files></Group><Group><GroupName>ST SPL and CMSIS (run setup_keil.ps1 first)</GroupName><Files>\n";
    for (const auto& driver : spl_driver_dependencies(files))
        file(std::string("Libraries/STM32F10x_StdPeriph_Driver/src/stm32f10x_") + driver + ".c", 1);
    file("Libraries/STM32F10x_StdPeriph_Driver/src/misc.c", 1);
    file("Libraries/CMSIS/CM3/DeviceSupport/ST/STM32F10x/system_stm32f10x.c", 1);
    file("Libraries/CMSIS/CM3/DeviceSupport/ST/STM32F10x/startup/arm/startup_stm32f10x_md.s", 2);
    o << "</Files></Group></Groups></Target></Targets></Project>\n";
    return o.str();
}

static GeneratedProject spl_project(const Cfg& c, const ComponentSpec& spec) {
    GeneratedProject out;
    auto& f = out.files;
    f["Core/Inc/mwb_config.h"] = spl_config(c);
    f["Core/Inc/stm32f10x_conf.h"] = R"C(#ifndef STM32F10X_CONF_H
#define STM32F10X_CONF_H
#include "stm32f10x_gpio.h"
#include "stm32f10x_rcc.h"
#include "stm32f10x_flash.h"
#include "stm32f10x_exti.h"
#include "stm32f10x_usart.h"
#include "stm32f10x_tim.h"
#include "misc.h"
#define assert_param(expr) ((void)0)
#endif
)C";
    f["Core/Inc/board.h"] = spl_header("MWB_BOARD_H", "void Board_Init(void);\nuint32_t Board_GetMs(void);\nvoid Board_DelayMs(uint32_t milliseconds);\nvoid Board_DelayUs(uint32_t microseconds);\nvoid Error_Handler(void);\n");
    f["Core/Src/board.c"] = spl_board_c();
    auto module = [&](const char* name, const std::string& api, const std::string& body) {
        std::string guard = "MWB_" + std::string(name) + "_H";
        std::transform(guard.begin(), guard.end(), guard.begin(), [](unsigned char v) { return (char)std::toupper(v); });
        f["Core/Inc/" + std::string(name) + ".h"] = spl_header(guard, api);
        f["Core/Src/" + std::string(name) + ".c"] = body;
    };
    if (c.led) module("bsp_led", "void MWB_LED_Init(void);\nvoid MWB_LED_Write(uint8_t on);\nvoid MWB_LED_Toggle(void);\nuint8_t MWB_LED_IsOn(void);", spl_led_c());
    if (c.key) module("bsp_key", "void MWB_KEY_Init(void);\nuint8_t MWB_KEY_IsPressed(void);\nuint8_t MWB_KEY_Process(void);\nuint8_t MWB_KEY_Level(void);", spl_key_c(c));
    if (c.uart) module("bsp_usart", "void MWB_USART_Init(void);\nvoid MWB_USART_Send(const char *text);\nvoid MWB_USART_Printf(const char *format, ...);\nuint8_t MWB_USART_TryRead(uint8_t *byte);", spl_uart_c(c));
    if (c.timer) module("bsp_timer", "void MWB_Timer_Init(void);\nuint8_t MWB_Timer_TakeFlag(void);\nuint32_t MWB_Timer_GetMs(void);", spl_timer_c(c));
    if (c.pwm) module("bsp_pwm", "void MWB_PWM_Init(void);\nvoid MWB_PWM_SetDuty(uint8_t percent);", spl_pwm_c(c));
    if (c.dht) module("bsp_dht11", "typedef struct {\n    uint8_t humidity_integer, humidity_decimal;\n    uint8_t temperature_integer, temperature_decimal;\n} MWB_DHT11_Data;\nvoid MWB_DHT11_Init(void);\nuint8_t MWB_DHT11_Read(MWB_DHT11_Data *data);", spl_dht_c());
    if (c.buzzer) module("bsp_buzzer", "void MWB_Buzzer_Init(void);\nvoid MWB_Buzzer_Write(uint8_t on);", spl_buzzer_c());
    std::string includes = "#include \"board.h\"\n";
    std::string init = "#include \"mwb_periph.h\"\n\nvoid MWB_Periph_Init(void)\n{\n";
    for (const auto& x : std::vector<std::pair<bool, std::pair<std::string, std::string>>>{
        {c.led, {"bsp_led", "MWB_LED"}}, {c.key, {"bsp_key", "MWB_KEY"}},
        {c.uart, {"bsp_usart", "MWB_USART"}}, {c.timer, {"bsp_timer", "MWB_Timer"}},
        {c.pwm, {"bsp_pwm", "MWB_PWM"}}, {c.dht, {"bsp_dht11", "MWB_DHT11"}},
        {c.buzzer, {"bsp_buzzer", "MWB_Buzzer"}}}) {
        if (x.first) { includes += "#include \"" + x.second.first + ".h\"\n"; init += "    " + x.second.second + "_Init();\n"; }
    }
    f["Core/Inc/mwb_periph.h"] = "#ifndef MWB_PERIPH_H\n#define MWB_PERIPH_H\n\n" + includes + "\nvoid MWB_Periph_Init(void);\nvoid MWB_Periph_Process(void);\nvoid MWB_App_OnKeyPress(void);\nvoid MWB_App_OnTimer(void);\n\n#endif\n";
    init += "}\n\nvoid MWB_Periph_Process(void)\n{\n";
    if (c.key && c.logic == "key_hold" && c.led) init += "    MWB_LED_Write(MWB_KEY_Level());\n";
    else if (c.key) init += "    if (MWB_KEY_Process()) { MWB_App_OnKeyPress(); }\n";
    if (c.timer) init += "    if (MWB_Timer_TakeFlag()) { MWB_App_OnTimer(); }\n";
    init += "}\n";
    f["Core/Src/mwb_periph.c"] = init;
    f["Core/Src/main.c"] = spl_main(c);
    f["Keil/MiniEmbedBuddy.uvprojx"] = spl_keil(f);
    f["Keil/stm32f103c8.sct"] = R"SCT(; STM32F103C8T6: 64 KiB Flash, 20 KiB SRAM. ARM Compiler 5 scatter file.
LR_IROM1 0x08000000 0x00010000 {
  ER_IROM1 0x08000000 0x00010000 {
    *.o (RESET, +First)
    *(InRoot$$Sections)
    .ANY (+RO)
  }
  RW_IRAM1 0x20000000 0x00005000 {
    .ANY (+RW +ZI)
  }
}
)SCT";
    f["setup_keil.ps1"] = R"PS(param(
    [Parameter(Mandatory=$true)][string]$SplRoot,
    [string]$CmsisRoot = ''
)
$ErrorActionPreference = 'Stop'
$source = Join-Path $SplRoot 'Libraries'
if (!(Test-Path -LiteralPath $source)) { $source = $SplRoot }
$header = Join-Path $source 'STM32F10x_StdPeriph_Driver\inc\stm32f10x_gpio.h'
$cmsis = Join-Path $source 'CMSIS\CM3\DeviceSupport\ST\STM32F10x\stm32f10x.h'
$dest = Join-Path $PSScriptRoot 'Libraries'
if (Test-Path -LiteralPath $dest) { throw 'Libraries already exists. Reuse it or choose a clean export folder.' }
if ((Test-Path -LiteralPath $header) -and (Test-Path -LiteralPath $cmsis)) {
    Copy-Item -LiteralPath $source -Destination $dest -Recurse
} else {
    # Keil STM32F1xx_DFP packs contain the same SPL under Device/StdPeriph_Driver.
    $device = Join-Path $SplRoot 'Device'
    if (!(Test-Path -LiteralPath $device)) { $device = $SplRoot }
    $packHeader = Join-Path $device 'StdPeriph_Driver\inc\stm32f10x_gpio.h'
    if (!(Test-Path -LiteralPath $packHeader)) {
        throw 'Expected an ST SPL package, Libraries directory, or STM32F1xx_DFP pack root.'
    }
    if (!$CmsisRoot) {
        $packRoot = Split-Path (Split-Path (Split-Path $device -Parent) -Parent) -Parent
        $arm = Join-Path (Split-Path $packRoot -Parent) 'ARM\CMSIS'
        if (Test-Path -LiteralPath $arm) {
            $versions = Get-ChildItem -LiteralPath $arm -Directory | Sort-Object { [version]$_.Name } -Descending
            foreach ($version in $versions) {
                $candidate = Join-Path $version.FullName 'CMSIS\Core\Include'
                if (Test-Path -LiteralPath (Join-Path $candidate 'core_cm3.h')) { $CmsisRoot = $candidate; break }
            }
        }
    }
    if (!(Test-Path -LiteralPath (Join-Path $CmsisRoot 'core_cm3.h'))) {
        throw 'Pass -CmsisRoot with the CMSIS/Core/Include directory containing core_cm3.h.'
    }
    $deviceDest = Join-Path $dest 'CMSIS\CM3\DeviceSupport\ST\STM32F10x'
    $coreDest = Join-Path $dest 'CMSIS\CM3\CoreSupport'
    New-Item -ItemType Directory -Path $deviceDest,$coreDest -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $device 'StdPeriph_Driver') -Destination (Join-Path $dest 'STM32F10x_StdPeriph_Driver') -Recurse
    Get-ChildItem -LiteralPath (Join-Path $device 'Include') -File | Copy-Item -Destination $deviceDest
    Copy-Item -LiteralPath (Join-Path $device 'Source\system_stm32f10x.c') -Destination $deviceDest
    $startupDest = Join-Path $deviceDest 'startup\arm'
    New-Item -ItemType Directory -Path $startupDest -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $device 'Source\ARM\startup_stm32f10x_md.s') -Destination $startupDest
    Get-ChildItem -LiteralPath $CmsisRoot -File | Copy-Item -Destination $coreDest
}
Write-Host 'ST SPL and CMSIS copied. Open Keil\MiniEmbedBuddy.uvprojx, then Build (F7).'
)PS";
    std::ostringstream readme;
    readme << "# STM32F103C8T6 标准库工程\n\n"
        "本工程使用 ST Standard Peripheral Library V3.5.0（SPL），不是 HAL。"
        "源码按 board、BSP 驱动和应用逻辑分层；中断只收集事件，业务在主循环处理。\n\n"
        "## 在 Keil 中编译和下载\n\n"
        "1. 安装 Keil MDK，启用 STM32F103C8 的器件支持及 ARM Compiler 5（本工程使用 C99）。\n"
        "2. 准备 ST 官方 STM32F10x_StdPeriph_Lib_V3.5.0，在导出目录执行：\n\n"
        "```powershell\n.\\setup_keil.ps1 -SplRoot 'D:\\SDK\\STM32F10x_StdPeriph_Lib_V3.5.0'\n```\n\n"
        "也支持本机已安装的 Keil DFP（只复制本地文件，不联网下载）：\n\n"
        "```powershell\n.\\setup_keil.ps1 -SplRoot 'D:\\Keil5s\\pack\\Keil\\STM32F1xx_DFP\\2.4.0' -CmsisRoot 'D:\\Keil5s\\pack\\ARM\\CMSIS\\5.9.0\\CMSIS\\Core\\Include'\n```\n\n"
        "3. 打开 `Keil/MiniEmbedBuddy.uvprojx`。应用和驱动源文件已列入工程；SDK 安装脚本会填充其引用的 `Libraries/`。\n"
        "4. 宏定义为 `USE_STDPERIPH_DRIVER,STM32F10X_MD,HSE_VALUE=8000000`，包含路径已写入工程。"
        "只使用一份 `system_stm32f10x.c` 和 `startup_stm32f10x_md.s`。\n"
        "5. F7 编译，选 ST-Link（SWD）并添加 STM32F10x 64 KB Flash 算法，再 Download。"
        "BOOT0=0，检查供电、地线、SWDIO/SWCLK。\n\n"
        "## 复制到已有 Keil 标准库工程\n\n"
        "把 `Core/Src/*.c` 加入工程，把 `Core/Inc` 加入 Include Paths。"
        "替换已有 main.c，移除重复 SysTick/EXTI/TIM/USART 中断函数；不要把这些源码直接混入 HAL 工程。"
        "引脚和周期在 `mwb_config.h` 统一修改。\n\n"
        "## 时钟与边界\n\n"
        "目标仅 STM32F103C8T6，Flash 64 KB、RAM 20 KB；默认板上 HSE 8 MHz、SYSCLK 72 MHz，APB1 36 MHz。"
        "其他晶振频率或芯片需要调整 Board_Init、Keil Device/存储和库宏。"
        "生成源码不等于已编译或已烧录；SDK 未配置时仍可导出，不能把源码检查当成 HEX 验证。\n\n"
        "## 文件分工\n\n| 文件 | 职责 |\n|---|---|\n"
        "| `Core/Src/main.c` | 应用状态、任务调度和业务回调 |\n"
        "| `Core/Src/board.c` / `Core/Inc/board.h` | 时钟、SysTick、延时 |\n"
        "| `Core/Inc/mwb_config.h` | 引脚、有效电平、频率和周期 |\n"
        "| `Core/Src/mwb_periph.c` | 外设初始化与事件编排 |\n"
        "| `Core/Src/bsp_*.c` / `Core/Inc/bsp_*.h` | 每个外设独立驱动、头文件和接口 |\n\n"
        "## 引脚分配与当前配置\n\n- 逻辑：`" << c.logic << "`\n- 事件周期：" << c.period_ms << " ms\n";
    if (c.led) readme << "- LED：" << c.led_pin << (c.led_active_low ? "，低电平点亮\n" : "，高电平点亮\n");
    if (c.key) readme << "- 按键：" << c.key_pin << "，下拉输入，按下为高电平，20 ms 非阻塞消抖\n";
    if (c.uart) readme << "- 串口：" << c.uart_inst << " " << c.baudrate << " 8N1，TX=" << c.uart_tx << " RX=" << c.uart_rx << "；RX 缓冲64字节（满时丢新数据）\n";
    if (c.timer) readme << "- 定时器：" << c.timer_inst << " PSC=" << c.timer_psc << " ARR=" << c.timer_arr << "，更新事件合并处理\n";
    if (c.pwm) readme << "- PWM：" << c.pwm_pin << " " << c.pwm_inst << " CH" << c.pwm_channel << "，" << c.pwm_freq << " Hz，" << c.pwm_duty << "%\n";
    if (c.dht) readme << "- DHT11：" << c.dht_pin << "，外接4.7k上拉到3.3V，上电稳定1.5s，2s采样；读取期间短暂关中断（约4ms），不适用于严格实时任务\n";
    if (c.buzzer && c.dht) readme << "- 蜂鸣器：" << c.buzzer_pin << "，经三极管驱动；温度超过" << c.threshold << "℃报警，传感器失败关闭输出（请按应用需求调整策略）\n";
    else if (c.buzzer) readme << "- 蜂鸣器：" << c.buzzer_pin << "，有源蜂鸣器经三极管驱动，高电平导通；主循环鸣叫 200 ms 后关闭 " << c.period_ms << " ms。源码未烧录。\n";
    if (c.logic == "key_hold") readme << "- 应用：按住按键点亮 LED，松开熄灭（20 ms 消抖）。源码未烧录。\n";
    if (c.logic == "usart_periodic") readme << "- 应用：每 " << c.period_ms << " ms 从串口发送 \"" << c.serial_text << "\"。源码未烧录。\n";
    if (c.logic == "dht_print" || (c.dht && c.uart && !c.buzzer)) readme << "- 应用：读取 DHT11 后从串口打印温湿度，不驱动蜂鸣器。源码未烧录。\n";
    readme << "\n## 验证顺序\n\n先检查无引脚冲突，再验证时钟、单个驱动、IRQ及串口输出，最后测试业务组合。"
        "复用/定时器冲突必须先解决，PC13 仅用于小电流负载，PA13/PA14 保留 SWD。\n";
    f["README.md"] = readme.str();
    f["PROJECT.md"] = readme.str() + "\n## 结构化组件配置\n\n```json\n" + spec.to_json().dump(2) + "\n```\n";
    f["project_manifest.json"] = json{{"framework", "spl"}, {"mcu", "STM32F103C8T6"},
        {"ide", "Keil MDK"}, {"spl_version", "3.5.0"}, {"vendor_sdk_bundled", false},
        {"defines", json::array({"USE_STDPERIPH_DRIVER", "STM32F10X_MD", "HSE_VALUE=8000000"})},
        {"include_paths", json::array({"Core/Inc", "Libraries/CMSIS/CM3/CoreSupport", "Libraries/CMSIS/CM3/DeviceSupport/ST/STM32F10x", "Libraries/STM32F10x_StdPeriph_Driver/inc"})}}.dump(2);
    out.summary = "已生成 STM32F103 SPL 标准库多文件工程（Keil + 独立 BSP 驱动 + Markdown 说明）";
    out.meta = json{{"framework", "spl"}, {"platform", "stm32"}, {"logic", c.logic}, {"files", f.size()}};
    return out;
}
