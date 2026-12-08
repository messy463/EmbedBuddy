#include "build.h"
#include "periph.h"
#include <cassert>
#include <iostream>
using namespace mwb;
int main() {
    const auto toolchain=detect_toolchain();
    const auto startup=find_cubef1("STM32F103C8T6");
    if (!toolchain.arm_ok() || startup.startup.empty() || startup.linker.empty()) {
        std::cout << "SKIP full SPL build requires Arm GCC and official F103 startup/linker\n"; return 0;
    }
    auto p=package_stm32_spl_sources({{"Core/Src/main.c",
        "#include \"board.h\"\n#include <stdio.h>\nvoid MissingDriver(void);\nint main(void){char text[32];Board_Init();MissingDriver();snprintf(text,sizeof(text),\"V=%.3f\",(double)Board_GetMs());if(text[0]=='V')GPIO_SetBits(GPIOC,GPIO_Pin_13);while(1){}}\n"}});
    BuildOptions options; options.task_id="spl_link_regression"; options.max_fix_rounds=1;
    BuildEngine engine;
    bool saw_link_error=false;
    engine.set_repair([&](SourceFiles& files,const std::vector<Diagnostic>& errors,int,std::string& summary) {
        for(const auto& error:errors) if(error.message.find("MissingDriver")!=std::string::npos)saw_link_error=true;
        if(!saw_link_error)return false;
        files["Core/Src/main.c"]+="\nvoid MissingDriver(void) { GPIO_SetBits(GPIOC, GPIO_Pin_13); }\n";
        summary="test supplies the missing cross-file implementation"; return true;
    });
    const auto result=engine.run(p.files,options);
    std::cout << result.error << "\nlevel=" << verify_level_key(result.level) << ", fixes=" << result.fix_rounds << "\n";
    assert(saw_link_error); assert(result.ok && result.real_build);
    assert(result.errors==0 && result.fix_rounds==1 && result.level==VerifyLevel::artifacts);
    assert(result.artifacts.size()==4);
    assert(result.log.find("_printf_float")!=std::string::npos);
    std::cout << "PASS real SPL compile/link catches undefined APIs, repairs and emits ELF/HEX/BIN/MAP\n";
}
