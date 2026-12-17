// 測試用命令列：從 stdin 逐行讀「cmd {json}」，輸出每個指令的 data。
#include <iostream>
#include "../src/engine.hpp"
int main() {
    mo::Engine e;
    std::string line;
    while (std::getline(std::cin, line)) {
        auto sp = line.find(' ');
        std::string cmd = line.substr(0, sp);
        mo::Json a = sp == std::string::npos ? mo::Json() : mo::Json::parse(line.substr(sp + 1));
        try { std::cout << e.handle(cmd, a) << "\n"; }
        catch (const std::exception& ex) { std::cout << "ERROR " << ex.what() << "\n"; }
    }
}
