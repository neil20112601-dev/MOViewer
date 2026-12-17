#include "gaussian_core.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mo {

// ───────────────────────── MappedFile ─────────────────────────

#ifdef _WIN32
void MappedFile::open(const std::filesystem::path& p) {
    close();
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) throw std::runtime_error("無法開啟檔案（被占用或路徑不存在）");
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart == 0) {
        CloseHandle(f);
        throw std::runtime_error("檔案是空的");
    }
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!m) {
        CloseHandle(f);
        throw std::runtime_error("建立檔案對映失敗");
    }
    void* v = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    if (!v) {
        CloseHandle(m);
        CloseHandle(f);
        throw std::runtime_error("對映檔案到記憶體失敗");
    }
    data_ = static_cast<const char*>(v);
    size_ = static_cast<size_t>(sz.QuadPart);
    h1_ = f;
    h2_ = m;
}
void MappedFile::close() {
    if (data_) UnmapViewOfFile(data_);
    if (h2_) CloseHandle(static_cast<HANDLE>(h2_));
    if (h1_) CloseHandle(static_cast<HANDLE>(h1_));
    data_ = nullptr; size_ = 0; h1_ = h2_ = nullptr;
}
#else
void MappedFile::open(const std::filesystem::path& p) {
    close();
    int fd = ::open(p.c_str(), O_RDONLY);
    if (fd < 0) throw std::runtime_error("無法開啟檔案");
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size == 0) {
        ::close(fd);
        throw std::runtime_error("檔案是空的");
    }
    void* v = mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
    if (v == MAP_FAILED) {
        ::close(fd);
        throw std::runtime_error("對映檔案到記憶體失敗");
    }
    data_ = static_cast<const char*>(v);
    size_ = static_cast<size_t>(st.st_size);
    h1_ = reinterpret_cast<void*>(static_cast<intptr_t>(fd));
}
void MappedFile::close() {
    if (data_) munmap(const_cast<char*>(data_), size_);
    if (h1_) ::close(static_cast<int>(reinterpret_cast<intptr_t>(h1_)));
    data_ = nullptr; size_ = 0; h1_ = h2_ = nullptr;
}
#endif

// ───────────────────────── 小工具 ─────────────────────────

namespace {

using sv = std::string_view;

inline bool isWs(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
inline bool isDigit(char c) { return c >= '0' && c <= '9'; }
inline bool isAlpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
// 原 regex 的 [-0-9A-Z/\+\*\s]
inline bool isOrbChar(char c) {
    return isDigit(c) || (c >= 'A' && c <= 'Z') || c == '-' || c == '/' || c == '+' || c == '*' || isWs(c);
}

sv trim(sv s) {
    while (!s.empty() && isWs(s.front())) s.remove_prefix(1);
    while (!s.empty() && isWs(s.back())) s.remove_suffix(1);
    return s;
}

// 逐行迭代，處理 \r\n；不配置記憶體
struct LineReader {
    const char* p;
    const char* end;
    LineReader(sv text, size_t from) : p(text.data() + from), end(text.data() + text.size()) {}
    bool next(sv& line) {
        if (p >= end) return false;
        const char* nl = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
        const char* e = nl ? nl : end;
        const char* le = e;
        if (le > p && le[-1] == '\r') --le;
        line = sv(p, static_cast<size_t>(le - p));
        p = nl ? nl + 1 : end;
        return true;
    }
};

size_t lineStartOf(sv text, size_t pos) {
    if (pos == 0) return 0;
    size_t p = text.rfind('\n', pos - 1);
    return p == sv::npos ? 0 : p + 1;
}
size_t lineEndOf(sv text, size_t pos) {
    size_t p = text.find('\n', pos);
    return p == sv::npos ? text.size() : p;
}

bool isCoefHeaderLine(sv line) {
    if (line.find("Alpha Molecular Orbital Coefficients") != sv::npos) return true;
    if (line.find("Beta Molecular Orbital Coefficients") != sv::npos) return true;
    sv t = trim(line);
    if (!t.empty() && t.back() == ':') t.remove_suffix(1);  // Gaussian 實際常帶冒號
    return t == "Molecular Orbital Coefficients";
}

// 找到最後一個「去除前後空白後恰為 Molecular Orbital Coefficients(:)」的行，回傳行首
size_t findPlainCoefHeader(sv text) {
    static const sv key = "Molecular Orbital Coefficients";
    size_t end = text.size();
    while (end > 0) {
        size_t p = text.rfind(key, end - 1);
        if (p == sv::npos) break;
        size_t ls = lineStartOf(text, p), le = lineEndOf(text, p);
        sv t = trim(text.substr(ls, le - ls));
        if (!t.empty() && t.back() == ':') t.remove_suffix(1);
        if (t == key) return ls;
        if (p == 0) break;
        end = p;
    }
    return sv::npos;
}

// -?\d+\.\d+ ；成功回傳結尾位置
bool matchFloat(sv s, size_t q, size_t& end) {
    size_t i = q, n = s.size();
    if (i < n && s[i] == '-') ++i;
    size_t d = i;
    while (i < n && isDigit(s[i])) ++i;
    if (i == d) return false;
    if (i >= n || s[i] != '.') return false;
    ++i;
    size_t f = i;
    while (i < n && isDigit(s[i])) ++i;
    if (i == f) return false;
    end = i;
    return true;
}

double toDouble(sv tok, bool* ok = nullptr) {
    double v = 0;
    auto r = std::from_chars(tok.data(), tok.data() + tok.size(), v);
    bool good = (r.ec == std::errc());
    if (ok) *ok = good;
    return good ? v : 0.0;
}

// 對應 r'^\s*(\d+).*?([OV])\s+(-?\d+\.\d+)'（search）
bool parseEnergyLine(sv s, int& idx, char& type, double& hartree) {
    size_t n = s.size(), i = 0;
    while (i < n && isWs(s[i])) ++i;
    size_t d0 = i;
    while (i < n && isDigit(s[i])) ++i;
    if (i == d0) return false;
    int v = 0;
    std::from_chars(s.data() + d0, s.data() + i, v);
    for (size_t p = i; p < n; ++p) {
        char c = s[p];
        if (c != 'O' && c != 'V') continue;
        size_t q = p + 1;
        if (q >= n || !isWs(s[q])) continue;
        while (q < n && isWs(s[q])) ++q;
        size_t fe;
        if (matchFloat(s, q, fe)) {
            idx = v;
            type = c;
            hartree = toDouble(s.substr(q, fe - q));
            return true;
        }
    }
    return false;
}

struct CoefRow {
    bool hasAtom = false;
    int atom = 0;
    sv elem, orb, vals;
};

// 對應 ([-0-9A-Z/\+\*\s]+?)\s+(-?\d+\.\d+.*) 的 lazy 比對
bool parseOrbAndVals(sv s, size_t pos, CoefRow& r) {
    size_t n = s.size();
    for (size_t k = pos + 1; k < n; ++k) {
        if (!isOrbChar(s[k - 1])) return false;
        if (!isWs(s[k])) continue;
        size_t q = k;
        while (q < n && isWs(s[q])) ++q;
        size_t fe;
        if (!matchFloat(s, q, fe)) continue;
        sv orb = trim(s.substr(pos, k - pos));
        if (orb.empty()) continue;
        r.orb = orb;
        r.vals = s.substr(q);
        return true;
    }
    return false;
}

// 對應 r'^\s*(\d+)\s+(?:(\d+)\s+([A-Za-z]{1,2})\s+)?(orb)\s+(float.*)'（match）
bool parseCoefRow(sv s, CoefRow& r) {
    size_t n = s.size(), i = 0;
    while (i < n && isWs(s[i])) ++i;
    size_t d = i;
    while (i < n && isDigit(s[i])) ++i;
    if (i == d) return false;
    size_t w = i;
    while (i < n && isWs(s[i])) ++i;
    if (i == w) return false;

    // 先嘗試帶「原子編號 元素」的版本
    size_t j = i, a0 = j;
    while (j < n && isDigit(s[j])) ++j;
    if (j > a0) {
        size_t a1 = j, w2 = j;
        while (j < n && isWs(s[j])) ++j;
        if (j > w2) {
            size_t e0 = j;
            while (j < n && isAlpha(s[j])) ++j;
            size_t el = j - e0;
            if (el >= 1 && el <= 2) {
                size_t w3 = j;
                while (j < n && isWs(s[j])) ++j;
                if (j > w3 && parseOrbAndVals(s, j, r)) {
                    r.hasAtom = true;
                    std::from_chars(s.data() + a0, s.data() + a1, r.atom);
                    r.elem = s.substr(e0, el);
                    return true;
                }
            }
        }
    }
    r.hasAtom = false;
    return parseOrbAndVals(s, i, r);
}

}  // namespace

// ───────────────────────── GaussianLog ─────────────────────────

uint32_t GaussianLog::internOrb(std::string_view s) {
    auto it = orbIndex_.find(std::string(s));
    if (it != orbIndex_.end()) return it->second;
    uint32_t id = static_cast<uint32_t>(orbNames_.size());
    orbNames_.emplace_back(s);
    orbIndex_.emplace(orbNames_.back(), id);
    return id;
}

void GaussianLog::open(const std::filesystem::path& p) {
    file_.open(p);
    path_ = p;
    spin_.clear();
    energies_.clear();
    hartreeLookup_.clear();
    coefMos_.clear(); coef_.clear(); basis_.clear(); atoms_.clear(); orbNames_.clear(); orbIndex_.clear();

    sv text = file_.view();
    auto locate = [&](const char* spin, SpinSections& sec) {
        std::string hdr = std::string("Orbital energies and kinetic energies (") + spin + ")";
        sec.energyPos = text.rfind(hdr);
        bool alpha = std::strcmp(spin, "alpha") == 0;
        std::string ch = alpha ? "Alpha Molecular Orbital Coefficients" : "Beta Molecular Orbital Coefficients";
        size_t c = text.rfind(ch);
        if (c != sv::npos) sec.coefPos = lineStartOf(text, c);
        else if (alpha) sec.coefPos = findPlainCoefHeader(text);  // 閉殼層 fallback
        else sec.coefPos = sv::npos;
    };
    locate("alpha", alpha_);
    locate("beta", beta_);
}

void GaussianLog::loadEnergies(const std::string& spin) {
    if (spin != "alpha" && spin != "beta") throw std::runtime_error("spin 必須是 alpha 或 beta");
    const SpinSections& sec = sections(spin);
    if (!sec.hasEnergies())
        throw std::runtime_error("找不到包含 'Orbital energies and kinetic energies (" + spin + ")' 的數據段落。");

    spin_ = spin;
    energies_.clear();
    hartreeLookup_.clear();
    coefMos_.clear(); coef_.clear(); basis_.clear(); atoms_.clear(); orbNames_.clear(); orbIndex_.clear();

    sv text = file_.view();
    size_t nl = text.find('\n', sec.energyPos);
    size_t start = nl == sv::npos ? text.size() : nl + 1;

    LineReader lr(text, start);
    sv line;
    while (lr.next(line)) {
        if (!energies_.empty() &&
            (trim(line).empty() || line.find("Orbital") != sv::npos || line.find("Molecular") != sv::npos))
            break;
        int idx; char type; double h;
        if (parseEnergyLine(line, idx, type, h)) {
            double ev = std::round(h * HARTREE_TO_EV * 1e6) / 1e6;
            energies_.push_back({idx, type, h, ev});
            if (idx >= 0 && idx < 4'000'000) {
                if (hartreeLookup_.size() <= static_cast<size_t>(idx)) hartreeLookup_.resize(idx + 1, 0.0);
                hartreeLookup_[idx] = h;
            }
        }
    }
    energies_.shrink_to_fit();
}

void GaussianLog::loadCoefficients(const std::vector<int>& selected) {
    if (spin_.empty()) throw std::runtime_error("請先讀取 MO 能量");
    const SpinSections& sec = sections(spin_);
    if (!sec.hasCoef()) throw std::runtime_error("找不到係數矩陣區塊。（log 需用 pop=full 輸出 MO 係數）");

    coefMos_.clear(); coef_.clear(); basis_.clear(); atoms_.clear(); orbNames_.clear(); orbIndex_.clear();

    std::vector<int> mos;
    for (int m : selected)
        if (m >= 1 && m < 4'000'000) mos.push_back(m);
    std::sort(mos.begin(), mos.end());
    mos.erase(std::unique(mos.begin(), mos.end()), mos.end());
    if (mos.empty()) throw std::runtime_error("沒有有效的 MO 編號");

    std::vector<int> slotOf(static_cast<size_t>(mos.back()) + 1, -1);
    for (size_t i = 0; i < mos.size(); ++i) slotOf[mos[i]] = static_cast<int>(i);
    std::vector<std::vector<double>> data(mos.size());

    sv text = file_.view();
    size_t nl = text.find('\n', sec.coefPos);
    size_t start = nl == sv::npos ? text.size() : nl + 1;

    LineReader lr(text, start);
    sv line, prev1, prev2;
    std::vector<int> ids;
    int blockCount = 0;

    auto step = [&](sv ln) -> bool {
        if (ln.find("Density Matrix") != sv::npos || ln.find("Standard orientation") != sv::npos) return false;
        if (isCoefHeaderLine(ln)) return false;  // 又遇到另一個係數區塊 → 結束

        if (ln.find("Eigenvalues --") != sv::npos) {
            ids.clear();
            sv t = prev2;  // 與原 Python 相同：MO 編號在 Eigenvalues 上兩行
            size_t i = 0;
            while (i < t.size()) {
                while (i < t.size() && isWs(t[i])) ++i;
                size_t b = i;
                while (i < t.size() && !isWs(t[i])) ++i;
                if (i > b) {
                    bool alld = true;
                    for (size_t k = b; k < i; ++k) if (!isDigit(t[k])) { alld = false; break; }
                    if (alld) { int v = 0; std::from_chars(t.data() + b, t.data() + i, v); ids.push_back(v); }
                }
            }
            ++blockCount;
            return true;
        }

        if (ids.empty()) return true;
        CoefRow r;
        if (!parseCoefRow(ln, r)) return true;

        if (blockCount == 1) {  // 基函數表只在第一個 block 建立一次
            if (r.hasAtom || atoms_.empty())
                atoms_.push_back({r.hasAtom ? r.atom : 0, r.hasAtom ? std::string(r.elem) : std::string()});
            basis_.push_back({static_cast<uint32_t>(atoms_.size() - 1), internOrb(r.orb)});
        }

        size_t k = 0, i = 0;
        sv v = r.vals;
        while (i < v.size() && k < ids.size()) {
            while (i < v.size() && isWs(v[i])) ++i;
            size_t b = i;
            while (i < v.size() && !isWs(v[i])) ++i;
            if (i == b) break;
            int id = ids[k++];
            if (static_cast<size_t>(id) < slotOf.size() && slotOf[id] >= 0)
                data[slotOf[id]].push_back(toDouble(v.substr(b, i - b)));
        }
        return true;
    };

    while (lr.next(line)) {
        if (!step(line)) break;
        prev2 = prev1;
        prev1 = line;
    }

    // 只保留實際有資料的 MO，並釋放多餘容量
    for (size_t i = 0; i < mos.size(); ++i) {
        if (data[i].empty()) continue;
        data[i].shrink_to_fit();
        coefMos_.push_back(mos[i]);
        coef_.push_back(std::move(data[i]));
    }
    basis_.shrink_to_fit();
    if (coefMos_.empty()) throw std::runtime_error("警告：未找到 MO 係數數據。");
}

}  // namespace mo
