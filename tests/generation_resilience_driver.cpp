#include "llm.h"
#include <iostream>

int main() {
    using namespace mwb;
    try {
        json request; std::cin>>request;
        auto flag=std::make_shared<std::atomic<bool>>(request.value("cancelled",false));
        LlmClient::set_cancellation(flag);
        auto result=LlmClient::generate_project(request.at("spec"),request.value("platform","stm32"),request.value("mcu","STM32F103C8T6"));
        LlmClient::set_cancellation(nullptr);
        std::cout<<json{{"ok",result.has_value()},{"result",result?*result:json()},{"error",LlmClient::last_error()}}.dump();
        return 0;
    } catch(const std::exception& error) {
        std::cerr<<error.what();return 2;
    }
}
