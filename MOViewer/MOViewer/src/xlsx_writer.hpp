// 零相依的串流式 .xlsx 寫出器：
//  * zip 使用 "stored"（不壓縮），邊寫邊算 CRC32，最後回頭修補 local header，
//    因此記憶體用量與資料量無關（只有一個 64KB 緩衝）。
//  * 儲存格用 inlineStr，不需要 sharedStrings。
#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace mo {

class ZipWriter {
public:
    explicit ZipWriter(const std::filesystem::path& p);
    void begin(const std::string& name);
    void write(const char* d, size_t n);
    void write(std::string_view s) { write(s.data(), s.size()); }
    void end();
    void finish();

private:
    struct Entry { std::string name; uint32_t crc; uint32_t size; uint32_t offset; };
    void u16(uint16_t v);
    void u32(uint32_t v);
    std::ofstream f_;
    std::vector<Entry> entries_;
    bool open_ = false;
    uint32_t crc_ = 0, size_ = 0, hdrOffset_ = 0;
    std::string curName_;
};

class XlsxWriter {
public:
    enum Style { Normal = 0, Header = 1, Coef5 = 2, Num6 = 3 };

    // 建立檔案並寫入固定部件；sheetNames 目前固定兩張：Energies / Coefficients
    XlsxWriter(const std::filesystem::path& p, const std::vector<std::string>& sheetNames);
    void beginSheet(const std::vector<double>& colWidths);
    void beginRow();
    void str(int col, std::string_view s, Style st = Normal);
    void num(int col, double v, Style st = Normal);
    void endRow();
    void skipRow() { ++row_; }
    void endSheet();
    void finish();
    int rowCount() const { return row_; }

private:
    void flush();
    ZipWriter zip_;
    size_t sheetCount_;
    size_t sheetNo_ = 0;
    std::string buf_;
    int row_ = 0;
};

}  // namespace mo
