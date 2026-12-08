#include "build.h"
#include "project.h"
#include "periph.h"
#include <filesystem>
#include <fstream>
#include <iostream>
int main(int argc,char** argv) {
    if (argc!=2) return 2;
    auto project=std::filesystem::u8path(argv[1]);
    auto files=mwb::read_project_text(project.u8string());
    for (auto it=files.begin(); it!=files.end();) {
        if (it->first.rfind("Libraries/",0)==0) it=files.erase(it);
        else ++it;
    }
    mwb::BuildOptions options;
    options.task_id="validation_generated";
    options.mcu="STM32F103C8T6";
    mwb::BuildEngine engine;
    auto result=engine.run(files,options);
    std::cout << result.error << "\nlevel=" << mwb::verify_level_key(result.level) << ", errors=" << result.errors << ", fix_rounds=" << result.fix_rounds << "\n";
    if (result.errors || result.level<mwb::VerifyLevel::syntax) return 1;
    const auto packaged=mwb::package_stm32_spl_sources(result.files);
    for (const auto& file : packaged.files) {
        if (files.count(file.first) && files.at(file.first)==file.second) continue;
        std::ofstream out(project/std::filesystem::u8path(file.first),std::ios::binary);
        out << file.second;
        out.close();
        if (!out) return 3;
    }
    return 0;
}
