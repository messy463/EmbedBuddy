#include "build.h"
#include <iostream>
int main() {
    using namespace mwb;
    json input; std::cin>>input;
    auto files=input.at("files").get<SourceFiles>();
    std::vector<Diagnostic> diagnostics;
    for(const auto& item:input.at("diagnostics"))
        diagnostics.push_back({item.at("file").get<std::string>(),1,1,"error","injected regression diagnostic","",""});
    std::string summary;
    const bool ok=llm_repair(files,diagnostics,1,summary);
    std::cout<<json{{"ok",ok},{"files",files},{"summary",summary}}.dump();
}
