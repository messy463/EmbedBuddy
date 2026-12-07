// Included by periph.cpp after the SPL project helpers.
GeneratedProject generate_tb6612_project(const json& spec) {
    Cfg cfg;
    ComponentSpec components;
    auto out = spl_project(cfg, components);
    auto& f = out.files;
    const int hz = spec.value("params", json::object()).value("motor_pwm_hz", 20000);
    if (hz < 1 || hz > 100000) throw std::runtime_error("TB6612 PWM频率必须在1到100000Hz之间");
    const int divisor = static_cast<int>((72000000LL + 65535LL * hz - 1) / (65535LL * hz));
    const int period = 72000000 / divisor / hz;
    f["Core/Inc/tb6612_config.h"] =
        "#ifndef TB6612_CONFIG_H\n#define TB6612_CONFIG_H\n#include \"stm32f10x.h\"\n"
        "/* STM32F103C8T6, HSE=8MHz, TIM3 clock=72MHz. Default pin mapping. */\n"
        "#define TB6612_DIR_PORT GPIOB\n#define TB6612_AIN1 GPIO_Pin_12\n#define TB6612_AIN2 GPIO_Pin_13\n"
        "#define TB6612_BIN1 GPIO_Pin_14\n#define TB6612_BIN2 GPIO_Pin_15\n"
        "#define TB6612_STBY_PORT GPIOB\n#define TB6612_STBY GPIO_Pin_0\n"
        "#define TB6612_PWM_PORT GPIOA\n#define TB6612_PWMA GPIO_Pin_6\n#define TB6612_PWMB GPIO_Pin_7\n"
        "#define TB6612_PWM_PSC " + std::to_string(divisor - 1) + "U\n#define TB6612_PWM_ARR " +
        std::to_string(period - 1) + "U\n#endif\n";
    f["Core/Inc/tb6612.h"] = R"C(#ifndef TB6612_H
#define TB6612_H
#include <stdint.h>
typedef enum { TB6612_CHANNEL_A = 0, TB6612_CHANNEL_B = 1 } TB6612_Channel;
void TB6612_Init(void);
void TB6612_Enable(uint8_t enabled);
/* Signed speed -1000..1000, clamped. Zero selects high-impedance Stop. */
void TB6612_SetSpeed(TB6612_Channel channel, int16_t speed);
void TB6612_Coast(TB6612_Channel channel);
void TB6612_Brake(TB6612_Channel channel);
#endif
)C";
    f["Core/Src/tb6612.c"] = R"C(#include "tb6612.h"
#include "tb6612_config.h"
#include "board.h"

static void compare(TB6612_Channel channel, uint16_t value)
{
    if (channel == TB6612_CHANNEL_A) TIM_SetCompare1(TIM3, value);
    else TIM_SetCompare2(TIM3, value);
}
static uint8_t valid(TB6612_Channel channel)
{
    return channel == TB6612_CHANNEL_A || channel == TB6612_CHANNEL_B;
}
static void direction(TB6612_Channel channel, uint8_t in1, uint8_t in2)
{
    uint16_t pin1 = channel == TB6612_CHANNEL_A ? TB6612_AIN1 : TB6612_BIN1;
    uint16_t pin2 = channel == TB6612_CHANNEL_A ? TB6612_AIN2 : TB6612_BIN2;
    GPIO_WriteBit(TB6612_DIR_PORT, pin1, in1 ? Bit_SET : Bit_RESET);
    GPIO_WriteBit(TB6612_DIR_PORT, pin2, in2 ? Bit_SET : Bit_RESET);
}
void TB6612_Init(void)
{
    GPIO_InitTypeDef gpio;
    TIM_TimeBaseInitTypeDef time;
    TIM_OCInitTypeDef oc;
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOB | RCC_APB2Periph_AFIO, ENABLE);
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM3, ENABLE);
    /* Set output latches before configuring outputs. STBY remains low. */
    GPIO_ResetBits(TB6612_DIR_PORT, TB6612_AIN1 | TB6612_AIN2 | TB6612_BIN1 | TB6612_BIN2);
    GPIO_ResetBits(TB6612_STBY_PORT, TB6612_STBY);
    GPIO_StructInit(&gpio);
    gpio.GPIO_Speed = GPIO_Speed_2MHz;
    gpio.GPIO_Mode = GPIO_Mode_Out_PP;
    gpio.GPIO_Pin = TB6612_AIN1 | TB6612_AIN2 | TB6612_BIN1 | TB6612_BIN2;
    GPIO_Init(TB6612_DIR_PORT, &gpio);
    gpio.GPIO_Pin = TB6612_STBY;
    GPIO_Init(TB6612_STBY_PORT, &gpio);
    gpio.GPIO_Mode = GPIO_Mode_AF_PP;
    gpio.GPIO_Pin = TB6612_PWMA | TB6612_PWMB;
    GPIO_Init(TB6612_PWM_PORT, &gpio);
    GPIO_PinRemapConfig(GPIO_PartialRemap_TIM3, DISABLE);
    GPIO_PinRemapConfig(GPIO_FullRemap_TIM3, DISABLE);
    TIM_DeInit(TIM3);
    TIM_TimeBaseStructInit(&time);
    time.TIM_Prescaler = TB6612_PWM_PSC;
    time.TIM_Period = TB6612_PWM_ARR;
    time.TIM_CounterMode = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM3, &time);
    TIM_OCStructInit(&oc);
    oc.TIM_OCMode = TIM_OCMode_PWM1;
    oc.TIM_OutputState = TIM_OutputState_Enable;
    oc.TIM_OCPolarity = TIM_OCPolarity_High;
    oc.TIM_Pulse = 0;
    TIM_OC1Init(TIM3, &oc);
    TIM_OC2Init(TIM3, &oc);
    TIM_OC1PreloadConfig(TIM3, TIM_OCPreload_Disable);
    TIM_OC2PreloadConfig(TIM3, TIM_OCPreload_Disable);
    TIM_ARRPreloadConfig(TIM3, ENABLE);
    TIM_Cmd(TIM3, ENABLE);
}
void TB6612_Enable(uint8_t enabled)
{
    if (!enabled) {
        GPIO_ResetBits(TB6612_STBY_PORT, TB6612_STBY);
        compare(TB6612_CHANNEL_A, 0);
        compare(TB6612_CHANNEL_B, 0);
    } else GPIO_SetBits(TB6612_STBY_PORT, TB6612_STBY);
}
void TB6612_Coast(TB6612_Channel channel)
{
    if (!valid(channel)) return;
    compare(channel, 0);
    direction(channel, 0, 0);
    compare(channel, TB6612_PWM_ARR + 1U);
}
void TB6612_Brake(TB6612_Channel channel)
{
    if (!valid(channel)) return;
    compare(channel, 0);
    direction(channel, 1, 1);
    compare(channel, TB6612_PWM_ARR + 1U);
}
void TB6612_SetSpeed(TB6612_Channel channel, int16_t speed)
{
    int32_t bounded = speed;
    uint32_t magnitude;
    if (!valid(channel)) return;
    if (bounded > 1000) bounded = 1000;
    if (bounded < -1000) bounded = -1000;
    if (bounded == 0) { TB6612_Coast(channel); return; }
    compare(channel, 0);
    Board_DelayUs(2);
    direction(channel, bounded > 0, bounded < 0);
    magnitude = bounded < 0 ? (uint32_t)(-bounded) : (uint32_t)bounded;
    compare(channel, (uint16_t)(((uint32_t)TB6612_PWM_ARR + 1U) * magnitude / 1000U));
}
)C";
    f["Core/Src/main.c"] = R"C(#include "board.h"
#include "tb6612.h"
int main(void)
{
    Board_Init();
    TB6612_Init();
    /* Boot in standby. Enable explicitly after checking wiring and supply. */
    /* TB6612_Enable(1); */
    /* TB6612_SetSpeed(TB6612_CHANNEL_A, 500); */ /* forward, 50% */
    /* TB6612_SetSpeed(TB6612_CHANNEL_B, -500); */ /* reverse, 50% */
    while (1) {
        /* Application commands: SetSpeed / Coast / Brake / Enable(0). */
    }
}
)C";
    const std::string doc =
        "\n## TB6612FNG 双通道直流电机驱动\n\n"
        "默认假设 STM32F103C8T6、8MHz HSE、72MHz TIM3。PWM为" + std::to_string(hz) + "Hz。\n\n"
        "| TB6612 信号 | STM32 | 功能 |\n|---|---|---|\n"
        "| PWMA | PA6 | TIM3_CH1 |\n| PWMB | PA7 | TIM3_CH2 |\n"
        "| AIN1/AIN2 | PB12/PB13 | A方向 |\n| BIN1/BIN2 | PB14/PB15 | B方向 |\n| STBY | PB0 | 高电平使能 |\n\n"
        "VCC接3.3V逻辑电源，VM按电机和模块额定值供电，STM32与驱动共地。VM工作范围2.5至13.5V，"
        "根据负载电流、散热和模块额定值选电源；电机从驱动VM供电。PA6/PA7固定映射TIM3，修改时需同时修改定时器通道配置。\n\n"
        "启动保持STBY低。检查接线后在main中显式调用TB6612_Enable(1)，再设置速度。"
        "速度范围-1000至1000，驱动会钳位越界值；0使用高阻停止。Coast使IN1=IN2=0、PWM=高，"
        "Brake使IN1=IN2=1；Enable(0)将整个芯片置为待机。切换方向前PWM归零，"
        "大惯性负载应由上层先降速停稳再反转。两个通道共享TIM3频率，TIM3不可同时用于其他独立时基。\n\n"
        "独立文件为tb6612.c、tb6612.h、tb6612_config.h；main给出使能、正反转和调速调用示例。"
        "此示例提供驱动接口，未添加编码器、PID或串口命令协议，未指定引脚与板型时使用上述默认值。\n\n"
        "参考 https://toshiba.semicon-storage.com/info/TB6612FNG_datasheet_en_20141001.pdf?did=10660&prodName=TB6612FNG\n";
    f["README.md"] += doc;
    f["PROJECT.md"] = f["README.md"];
    f["wiring.md"] = doc;
    f["Keil/MiniEmbedBuddy.uvprojx"] = spl_keil(f);
    auto manifest = json::parse(f["project_manifest.json"]);
    manifest["devices"] = json::array({"TB6612FNG"});
    manifest["pwm_hz"] = hz;
    manifest["assumptions"] = json::array({"STM32F103C8T6", "HSE 8MHz", "TIM3 CH1=PA6 CH2=PA7"});
    f["project_manifest.json"] = manifest.dump(2);
    out.summary = "已生成TB6612FNG双通道SPL驱动、配置头文件、Keil工程及接线说明";
    return out;
}
