#pragma once
#include "common.h"
#include <map>
#include <regex>
#include <algorithm>

namespace mwb {
inline std::string check_requested_code(const json& spec,
    const std::map<std::string,std::string>& files, bool stm32) {
    std::string source;
    for (const auto& f : files) if (std::regex_search(f.first,std::regex("\\.(c|h|cpp|hpp|ino)$",std::regex::icase)))
        source += "\n" + f.second;
    if (spec.value("mode","")=="custom" &&
        std::regex_search(source,std::regex("\\bTODO\\b|\\bFIXME\\b|驱动骨架|实现待补全")))
        return "定制源码仍包含待实现标记，请完成业务和驱动后交付";
    source = std::regex_replace(source,std::regex("/\\*[\\s\\S]*?\\*/|//[^\\n]*"),"");
    std::string low = source;
    std::transform(low.begin(),low.end(),low.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    if (stm32 && (source.find("HAL_")!=std::string::npos || source.find("stm32f1xx_hal")!=std::string::npos))
        return "用户要求STM32标准库SPL，生成代码却使用HAL";
    for (const auto* function : {"Error_Handler", "SysTick_Handler", "SystemClock_Config", "Board_Init"}) {
        const std::regex definition(std::string("\\b")+function+"\\s*\\([^)]*\\)\\s*\\{");
        if (std::distance(std::sregex_iterator(source.begin(),source.end(),definition),std::sregex_iterator()) > 1)
            return std::string(function)+"重复定义，请仅在一个源文件中实现";
    }
    for (const auto& device : spec.value("required_devices",json::array())) {
        if (!device.is_string()) return "器件需求应为型号字符串";
        const std::string name = device.get<std::string>();
        auto identity=[](std::string value) {
            std::transform(value.begin(),value.end(),value.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
            return std::regex_replace(value,std::regex("[^a-z0-9]"),"");
        };
        const auto device_id=identity(name);
        bool driver = false;
        for (const auto& f : files) {
            std::string path=f.first;
            std::transform(path.begin(),path.end(),path.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
            if (identity(path).find(device_id)==std::string::npos || !std::regex_search(path,
                std::regex(stm32 ? "\\.(c|cpp)$" : "\\.(c|cpp|ino)$"))) continue;
            auto body=std::regex_replace(f.second,std::regex("/\\*[\\s\\S]*?\\*/|//[^\\n]*"),"");
            if (std::regex_search(body,std::regex("\\)\\s*\\{"))) driver=true;
        }
        if (device_id.empty() || identity(low).find(device_id)==std::string::npos || !driver)
            return "缺少用户指定器件"+name+"的独立驱动实现";
    }
    const auto devices=spec.value("required_devices",json::array());
    const bool tb6612=std::find(devices.begin(),devices.end(),json("tb6612"))!=devices.end();
    for (const auto& feature : spec.value("features",json::array())) {
        if (feature=="motor" && tb6612 && (source.find("TIM_")==std::string::npos && low.find("analogwrite")==std::string::npos &&
            low.find("ledc")==std::string::npos && low.find("pwm")==std::string::npos)) return "TB6612电机需求缺少PWM调速实现";
        if (feature=="usart" && source.find("USART_")==std::string::npos && source.find("Serial")==std::string::npos)
            return "串口需求缺少串口驱动实现";
        if (feature=="pwm" && devices.empty() && source.find("TIM_")==std::string::npos && low.find("analogwrite")==std::string::npos &&
            low.find("ledc")==std::string::npos) return "PWM需求缺少PWM驱动实现";
    }
    return "";
}
}
