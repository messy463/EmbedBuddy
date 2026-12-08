#include "common.h"
#include <iostream>
int main() {
    using namespace mwb;
    try {
        json args;std::cin>>args;
        ToolRegistry registry;
        auto* tool=registry.get("hardware_doc_generator");
        if(!tool)return 2;
        const auto result=tool->run(args);
        json files=json::array();
        for(const auto& file:result.files)files.push_back({{"name",file.first},{"content",file.second}});
        std::cout<<json{{"ok",result.ok},{"error",result.error},{"output",result.output},{"data",result.data},{"files",files}}.dump();
        return result.ok?0:1;
    }catch(const std::exception& e){std::cerr<<e.what();return 3;}
}
