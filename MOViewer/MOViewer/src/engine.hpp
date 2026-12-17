// UI 指令層：與 Win32 / WebView2 完全無關，所以能在任何平台單獨測試。
// 每個指令回傳「data」的 JSON 字串；失敗丟 std::runtime_error（訊息直接顯示給使用者）。
#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "gaussian_core.hpp"
#include "json_mini.hpp"

namespace mo {

class Engine {
public:
    // cmd: openPath | loadEnergies | loadCoefficients | setFilter | getView | exportXlsx
    std::string handle(const std::string& cmd, const Json& args);

    std::string openFile(const std::filesystem::path& p);
    std::string exportXlsx(const std::filesystem::path& out, int blockSize);

private:
    std::string loadEnergies(const std::string& spin);
    std::string loadCoefficients(const std::vector<int>& mos);
    std::string setFilter(const Json& filters);
    std::string getView(int r0, int n, int c0, int m) const;

    GaussianLog log_;
    std::vector<int> selectedMos_;    // 使用者選取（遞增），對應 Python 的 selected_mos
    std::vector<uint32_t> rows_;      // 目前過濾 + 排序後的基函數索引
    bool filterReady_ = false;
};

std::string pathToUtf8(const std::filesystem::path& p);
std::filesystem::path pathFromUtf8(const std::string& s);

}  // namespace mo
