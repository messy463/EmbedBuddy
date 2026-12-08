#include "diagram.h"
#include <cassert>
#include <iostream>
using namespace mwb;
static json source(const char* name,const char* content) {return {{"name",name},{"content",content}};}
static json board={{"name","STM32F103C8T6 Blue Pill"},{"mcu","STM32F103C8T6"},{"voltage","3.3V"}};
static bool has(const json& j,const char* pin,const char* role) {
    for(const auto& a:j["assigns"])if(a["pin"]==pin && a["device_pin"]==role)return true;
    return false;
}
int main() {
    auto buzzer=resolve_hardware_connections(json::array(),json::array({source("Core/Src/buzzer.c",R"(
#define BZ_PORT GPIOB
#define BZ_PIN GPIO_Pin_8
void init(void){GPIO_InitTypeDef gpio;gpio.GPIO_Pin=BZ_PIN;gpio.GPIO_Mode=GPIO_Mode_AF_PP;GPIO_Init(BZ_PORT,&gpio);TIM_OC3Init(TIM4,0);}
/* gpio.GPIO_Pin=GPIO_Pin_12;GPIO_Init(GPIOA,&gpio); */
const char* documentation="gpio.GPIO_Pin=GPIO_Pin_14;GPIO_Init(GPIOC,&gpio);";+)" )}),board);
    assert(has(buzzer,"PB8","SIG"));assert(!has(buzzer,"PA12","SIG"));
    assert(buzzer["assigns"].size()==3);
    auto images=generate_diagrams(buzzer["assigns"],board);
    assert(images.first.find("PB8")!=std::string::npos && images.second.find("PB8")!=std::string::npos);
    assert(images.second.find("S8050")!=std::string::npos);
    auto conflict=resolve_hardware_connections(json::array({{{"name","buzzer"},{"pin","PB1"},{"device_pin","SIG"}}}),
        json::array({source("buzzer.c","void init(){GPIO_InitTypeDef g;g.GPIO_Pin=GPIO_Pin_8;GPIO_Init(GPIOB,&g);}")}),board);
    assert(has(conflict,"PB8","SIG") && !has(conflict,"PB1","SIG") && !conflict["warnings"].empty());
    auto motor=resolve_hardware_connections(json::array(),json::array({source("tb6612.c",R"(
#define TB6612_PIN_AIN1 GPIO_Pin_12
#define TB6612_PIN_AIN2 GPIO_Pin_13
#define TB6612_PIN_BIN1 GPIO_Pin_14
#define TB6612_PIN_BIN2 GPIO_Pin_15
#define TB6612_PIN_STBY GPIO_Pin_0
#define TB6612_PIN_PWMA GPIO_Pin_6
#define TB6612_PIN_PWMB GPIO_Pin_7
void init(){GPIO_InitTypeDef g;
g.GPIO_Pin=TB6612_PIN_AIN1|TB6612_PIN_AIN2|TB6612_PIN_BIN1|TB6612_PIN_BIN2|TB6612_PIN_STBY;GPIO_Init(GPIOB,&g);
g.GPIO_Pin=TB6612_PIN_PWMA|TB6612_PIN_PWMB;GPIO_Init(GPIOA,&g);}
)" )}),board);
    assert(has(motor,"PB12","AIN1") && has(motor,"PB13","AIN2") && has(motor,"PB14","BIN1") && has(motor,"PB15","BIN2"));
    assert(has(motor,"PA6","PWMA") && has(motor,"PA7","PWMB") && has(motor,"PB0","STBY"));
    assert(has(motor,"VM_EXT","VM") && has(motor,"MOTOR_A1","AO1") && has(motor,"MOTOR_B2","BO2"));
    images=generate_diagrams(motor["assigns"],board);
    for(const auto* pin:{"PA6","PA7","PB12","PB13","PB14","PB15","PB0","VM_EXT","MOTOR_A1","MOTOR_B2"}) {
        assert(images.first.find(pin)!=std::string::npos);assert(images.second.find(pin)!=std::string::npos);
    }
    auto serial=resolve_hardware_connections(json::array(),json::array({source("usart.c",R"(
void init(){GPIO_InitTypeDef g;g.GPIO_Pin=GPIO_Pin_9;g.GPIO_Mode=GPIO_Mode_AF_PP;GPIO_Init(GPIOA,&g);
g.GPIO_Pin=GPIO_Pin_10;g.GPIO_Mode=GPIO_Mode_IN_FLOATING;GPIO_Init(GPIOA,&g);USART_Cmd(USART1,ENABLE);}
)" )}),board);
    assert(has(serial,"PA9","RX") && has(serial,"PA10","TX"));
    auto i2c=resolve_hardware_connections(json::array(),json::array({source("soft_i2c.c",R"(
#define PORT GPIOB
#define SCL_PIN GPIO_Pin_6
#define SDA_PIN GPIO_Pin_7
void init(){GPIO_InitTypeDef g;g.GPIO_Pin=SCL_PIN|SDA_PIN;GPIO_Init(PORT,&g);}
)" )}),board,{{"required_devices",json::array({"mpu6050"})}});
    assert(has(i2c,"PB6","SCL") && has(i2c,"PB7","SDA"));
    auto dynamic=resolve_hardware_connections(json::array(),json::array({source("driver.c",R"(
void init(GPIO_TypeDef* port,unsigned pin){GPIO_InitTypeDef g;g.GPIO_Pin=pin;GPIO_Init(port,&g);}
)" )}),board);
    assert(dynamic["assigns"].empty() && !dynamic["warnings"].empty());
    auto scope=resolve_hardware_connections(json::array(),json::array({source("driver.c",R"(
void first(){GPIO_InitTypeDef g;g.GPIO_Pin=GPIO_Pin_8;GPIO_Init(GPIOB,&g);}
void second(){GPIO_InitTypeDef g;GPIO_StructInit(&g);GPIO_Init(GPIOA,&g);}
)" )}),board);
    for(const auto& a:scope["assigns"])assert(a["pin"]!="PA8");
    auto ambiguous=resolve_hardware_connections(json::array(),json::array({source("driver.c",R"(
#ifdef OTHER_BOARD
#define PORT GPIOA
#else
#define PORT GPIOB
#endif
void init(){GPIO_InitTypeDef g;g.GPIO_Pin=GPIO_Pin_3;GPIO_Init(PORT,&g);}
)" )}),board);
    assert(ambiguous["assigns"].empty());
    auto uno=resolve_hardware_connections(json::array({{{"name","led"},{"pin","D13"},{"device_pin","A"}}}),
        json::array({source("main.ino","void setup(){pinMode(LED_BUILTIN,OUTPUT);}void loop(){}")}),
        {{"mcu","ATmega328P"},{"voltage","5V"}});
    assert(has(uno,"D13","A"));
    auto led=resolve_hardware_connections(json::array({
        {{"name","LED"},{"pin","PC13"},{"device_pin","ANODE"},{"type","digital"},{"voltage","3.3V"},
         {"desc","LED 输出（限流电阻 220Ω~1kΩ）"}}
    }), json::array(), board);
    assert(has(led,"PC13","K"));
    bool pc13=false;
    for(const auto& a:led["assigns"]) if(a.value("pin","")=="PC13" && a.value("device_pin","")=="K") {
        assert(a.value("active_low", false)==true);
        assert(a.value("desc","").find("低电平点亮")!=std::string::npos);
        assert(a.value("desc","").find("高电平点亮")==std::string::npos);
        pc13=true;
    }
    assert(pc13);
    auto led_svg=generate_diagrams(led["assigns"], board);
    assert(led_svg.second.find("低电平点亮；K接GPIO")!=std::string::npos);
    assert(led_svg.second.find("高电平点亮")==std::string::npos);
    assert(led_svg.second.find(">GND<")==std::string::npos);
    auto high=resolve_hardware_connections(json::array({
        {{"name","LED"},{"pin","PA1"},{"device_pin","ANODE"},{"type","digital"},{"voltage","3.3V"},
         {"active_low", false},{"desc","外接 LED（高电平点亮）"}}
    }), json::array(), board);
    assert(has(high,"PA1","ANODE"));
    auto high_svg=generate_diagrams(high["assigns"], board);
    assert(high_svg.second.find("高电平点亮；A经限流电阻接GPIO")!=std::string::npos);
    assert(high_svg.second.find("K接GPIO")==std::string::npos);
    std::cout<<"PASS empty-metadata recovery, macro aliases, comments/strings, conflict correction, all motor pins and external supply, UART crossover, I2C, Arduino, unresolved dynamic/conditional pins, PC13 active-low circuit\n";
}
