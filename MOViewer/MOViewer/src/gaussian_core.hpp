// Gaussian .log 的 MO 能量 / 係數解析核心（取代原 Python 的 GaussianMOParser）
//
// 記憶體策略：
//  * 以 memory-map 讀檔，不把整個檔案切成 list[str]（Python 版會有數倍檔案大小的開銷）。
//  * 不使用 std::regex；逐行以 string_view 掃描，零配置。
//  * 只保存「被選 MO」的係數；基函數表（原子/元素/軌域名）只存一份。
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mo {

constexpr double HARTREE_TO_EV = 27.2114;

class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile() { close(); }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    void open(const std::filesystem::path& p);  // 失敗丟 std::runtime_error
    void close();
    std::string_view view() const { return {data_, size_}; }
    size_t size() const { return size_; }

private:
    const char* data_ = nullptr;
    size_t size_ = 0;
    void* h1_ = nullptr;  // Windows: file handle / POSIX: fd (cast)
    void* h2_ = nullptr;  // Windows: mapping handle
};

struct MoEnergy {
    int idx;
    char type;  // 'O' occupied / 'V' virtual
    double hartree;
    double ev;
};

struct BasisFn {
    uint32_t atomSlot;  // atoms_ 的索引
    uint32_t orbId;     // orbNames_ 的索引
};

struct AtomInfo {
    int idx;           // Gaussian 原子編號 (1-based)
    std::string elem;
};

struct SpinSections {
    size_t energyPos = std::string::npos;  // 「Orbital energies ... (spin)」標題位置
    size_t coefPos = std::string::npos;    // 係數區塊標題「行首」位置
    bool hasEnergies() const { return energyPos != std::string::npos; }
    bool hasCoef() const { return coefPos != std::string::npos; }
};

class GaussianLog {
public:
    void open(const std::filesystem::path& p);
    const std::filesystem::path& path() const { return path_; }
    size_t fileSize() const { return file_.size(); }

    const SpinSections& sections(const std::string& spin) const { return spin == "beta" ? beta_ : alpha_; }

    // 讀取 MO 能量（對應 Python parse_energies）。spin = "alpha" | "beta"
    void loadEnergies(const std::string& spin);
    const std::vector<MoEnergy>& energies() const { return energies_; }
    double hartreeOf(int mo) const {
        return (mo >= 0 && static_cast<size_t>(mo) < hartreeLookup_.size()) ? hartreeLookup_[mo] : 0.0;
    }
    const std::string& spin() const { return spin_; }

    // 讀取選定 MO 的係數（對應 Python parse_coefficients）
    void loadCoefficients(const std::vector<int>& selectedMos);

    // 已載入係數的 MO（遞增排序）與其資料
    const std::vector<int>& coefMos() const { return coefMos_; }
    size_t basisCount() const { return basis_.size(); }
    const std::vector<BasisFn>& basis() const { return basis_; }
    const std::vector<AtomInfo>& atoms() const { return atoms_; }
    const std::string& orbName(uint32_t id) const { return orbNames_[id]; }
    // 第 slot 個已載入 MO 的第 bf 個基函數係數；沒資料回傳 false
    bool coef(size_t slot, size_t bf, double& v) const {
        if (slot >= coef_.size() || bf >= coef_[slot].size()) return false;
        v = coef_[slot][bf];
        return true;
    }

private:
    uint32_t internOrb(std::string_view s);

    std::filesystem::path path_;
    MappedFile file_;
    SpinSections alpha_, beta_;

    std::string spin_;
    std::vector<MoEnergy> energies_;
    std::vector<double> hartreeLookup_;

    std::vector<int> coefMos_;                  // 遞增
    std::vector<std::vector<double>> coef_;     // [slot][basis index]
    std::vector<BasisFn> basis_;
    std::vector<AtomInfo> atoms_;
    std::vector<std::string> orbNames_;
    std::unordered_map<std::string, uint32_t> orbIndex_;
};

}  // namespace mo
