#include "xlsx_writer.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <stdexcept>

namespace mo {

namespace {

const std::array<uint32_t, 256>& crcTable() {
    static const std::array<uint32_t, 256> t = [] {
        std::array<uint32_t, 256> a{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            a[i] = c;
        }
        return a;
    }();
    return t;
}

uint32_t crcUpdate(uint32_t crc, const char* d, size_t n) {
    const auto& t = crcTable();
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = t[(crc ^ static_cast<unsigned char>(d[i])) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

void xmlEscape(std::string& out, std::string_view s) {
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
}

std::string colName(int c) {
    std::string s;
    for (++c; c > 0; c = (c - 1) / 26) s.insert(s.begin(), static_cast<char>('A' + (c - 1) % 26));
    return s;
}

}  // namespace

// ───────────────────────── ZipWriter ─────────────────────────

ZipWriter::ZipWriter(const std::filesystem::path& p) : f_(p, std::ios::binary | std::ios::trunc) {
    if (!f_) throw std::runtime_error("無法建立輸出檔（路徑不可寫入或檔案已被 Excel 開啟）");
}
void ZipWriter::u16(uint16_t v) {
    char b[2] = {static_cast<char>(v & 0xFF), static_cast<char>(v >> 8)};
    f_.write(b, 2);
}
void ZipWriter::u32(uint32_t v) {
    char b[4] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF),
                 static_cast<char>((v >> 16) & 0xFF), static_cast<char>(v >> 24)};
    f_.write(b, 4);
}
void ZipWriter::begin(const std::string& name) {
    if (open_) throw std::logic_error("zip entry 尚未結束");
    hdrOffset_ = static_cast<uint32_t>(f_.tellp());
    curName_ = name;
    u32(0x04034B50);
    u16(20);      // version needed
    u16(0x0800);  // UTF-8 names
    u16(0);       // stored
    u16(0);       // time
    u16(0x21);    // date 1980-01-01
    u32(0); u32(0); u32(0);  // crc/size 之後回填
    u16(static_cast<uint16_t>(name.size()));
    u16(0);
    f_.write(name.data(), static_cast<std::streamsize>(name.size()));
    crc_ = 0; size_ = 0; open_ = true;
}
void ZipWriter::write(const char* d, size_t n) {
    f_.write(d, static_cast<std::streamsize>(n));
    crc_ = crcUpdate(crc_, d, n);
    size_ += static_cast<uint32_t>(n);
}
void ZipWriter::end() {
    auto cur = f_.tellp();
    f_.seekp(static_cast<std::streamoff>(hdrOffset_) + 14);
    u32(crc_); u32(size_); u32(size_);
    f_.seekp(cur);
    entries_.push_back({curName_, crc_, size_, hdrOffset_});
    open_ = false;
}
void ZipWriter::finish() {
    uint32_t cdStart = static_cast<uint32_t>(f_.tellp());
    for (const auto& e : entries_) {
        u32(0x02014B50);
        u16(20); u16(20); u16(0x0800); u16(0); u16(0); u16(0x21);
        u32(e.crc); u32(e.size); u32(e.size);
        u16(static_cast<uint16_t>(e.name.size()));
        u16(0); u16(0); u16(0); u16(0); u32(0);
        u32(e.offset);
        f_.write(e.name.data(), static_cast<std::streamsize>(e.name.size()));
    }
    uint32_t cdEnd = static_cast<uint32_t>(f_.tellp());
    u32(0x06054B50);
    u16(0); u16(0);
    u16(static_cast<uint16_t>(entries_.size()));
    u16(static_cast<uint16_t>(entries_.size()));
    u32(cdEnd - cdStart);
    u32(cdStart);
    u16(0);
    f_.flush();
    if (!f_) throw std::runtime_error("寫入輸出檔失敗（磁碟已滿？）");
    f_.close();
}

// ───────────────────────── XlsxWriter ─────────────────────────

XlsxWriter::XlsxWriter(const std::filesystem::path& p, const std::vector<std::string>& names)
    : zip_(p), sheetCount_(names.size()) {
    std::string ct =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>";
    for (size_t i = 1; i <= names.size(); ++i)
        ct += "<Override PartName=\"/xl/worksheets/sheet" + std::to_string(i) +
              ".xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>";
    ct += "</Types>";
    zip_.begin("[Content_Types].xml"); zip_.write(ct); zip_.end();

    zip_.begin("_rels/.rels");
    zip_.write(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
        "</Relationships>");
    zip_.end();

    std::string wb =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"><sheets>";
    std::string rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
    for (size_t i = 0; i < names.size(); ++i) {
        std::string n = std::to_string(i + 1);
        wb += "<sheet name=\"";
        xmlEscape(wb, names[i]);
        wb += "\" sheetId=\"" + n + "\" r:id=\"rId" + n + "\"/>";
        rels += "<Relationship Id=\"rId" + n +
                "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet" +
                n + ".xml\"/>";
    }
    wb += "</sheets></workbook>";
    rels += "<Relationship Id=\"rId" + std::to_string(names.size() + 1) +
            "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
            "</Relationships>";
    zip_.begin("xl/workbook.xml"); zip_.write(wb); zip_.end();
    zip_.begin("xl/_rels/workbook.xml.rels"); zip_.write(rels); zip_.end();

    zip_.begin("xl/styles.xml");
    zip_.write(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<numFmts count=\"2\"><numFmt numFmtId=\"164\" formatCode=\"0.00000\"/><numFmt numFmtId=\"165\" formatCode=\"0.000000\"/></numFmts>"
        "<fonts count=\"2\"><font><sz val=\"11\"/><name val=\"Calibri\"/></font><font><b/><sz val=\"11\"/><name val=\"Calibri\"/></font></fonts>"
        "<fills count=\"3\"><fill><patternFill patternType=\"none\"/></fill><fill><patternFill patternType=\"gray125\"/></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FFE8EEFB\"/><bgColor indexed=\"64\"/></patternFill></fill></fills>"
        "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
        "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
        "<cellXfs count=\"4\">"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
        "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"2\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\"/>"
        "<xf numFmtId=\"164\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/>"
        "<xf numFmtId=\"165\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/>"
        "</cellXfs>"
        "<cellStyles count=\"1\"><cellStyle name=\"Normal\" xfId=\"0\" builtinId=\"0\"/></cellStyles>"
        "</styleSheet>");
    zip_.end();
    buf_.reserve(1 << 16);
}

void XlsxWriter::flush() {
    if (!buf_.empty()) { zip_.write(buf_); buf_.clear(); }
}

void XlsxWriter::beginSheet(const std::vector<double>& widths) {
    ++sheetNo_;
    row_ = 0;
    zip_.begin("xl/worksheets/sheet" + std::to_string(sheetNo_) + ".xml");
    buf_ = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
           "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">";
    if (!widths.empty()) {
        buf_ += "<cols>";
        for (size_t i = 0; i < widths.size(); ++i) {
            std::string n = std::to_string(i + 1);
            buf_ += "<col min=\"" + n + "\" max=\"" + n + "\" width=\"" + std::to_string(widths[i]) + "\" customWidth=\"1\"/>";
        }
        buf_ += "</cols>";
    }
    buf_ += "<sheetData>";
}

void XlsxWriter::beginRow() {
    ++row_;
    buf_ += "<row r=\"" + std::to_string(row_) + "\">";
}

void XlsxWriter::str(int col, std::string_view s, Style st) {
    buf_ += "<c r=\"" + colName(col) + std::to_string(row_) + "\" t=\"inlineStr\"";
    if (st) buf_ += " s=\"" + std::to_string(static_cast<int>(st)) + "\"";
    buf_ += "><is><t xml:space=\"preserve\">";
    xmlEscape(buf_, s);
    buf_ += "</t></is></c>";
}

void XlsxWriter::num(int col, double v, Style st) {
    if (!std::isfinite(v)) return;
    char tmp[40];
    auto r = std::to_chars(tmp, tmp + sizeof tmp, v);  // 最短可還原表示，如 0.12345
    buf_ += "<c r=\"" + colName(col) + std::to_string(row_) + "\"";
    if (st) buf_ += " s=\"" + std::to_string(static_cast<int>(st)) + "\"";
    buf_ += "><v>";
    buf_.append(tmp, r.ptr);
    buf_ += "</v></c>";
}

void XlsxWriter::endRow() {
    buf_ += "</row>";
    if (buf_.size() > (1u << 16)) flush();
}

void XlsxWriter::endSheet() {
    buf_ += "</sheetData></worksheet>";
    flush();
    zip_.end();
}

void XlsxWriter::finish() { zip_.finish(); }

}  // namespace mo
