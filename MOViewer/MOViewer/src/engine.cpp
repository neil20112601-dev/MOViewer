#include "engine.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <stdexcept>

#include "xlsx_writer.hpp"

namespace mo {

namespace {

void appendNum(std::string& out, double v) {
    if (!std::isfinite(v)) { out += "null"; return; }
    char tmp[40];
    auto r = std::to_chars(tmp, tmp + sizeof tmp, v);
    out.append(tmp, r.ptr);
}

std::string upper(std::string s) {
    for (char& c : s) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return s;
}

std::string moLabel(int mo, double hartree) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "MO %d (%.4f eV)", mo, hartree * HARTREE_TO_EV);
    return buf;
}

}  // namespace

std::string pathToUtf8(const std::filesystem::path& p) {
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}
std::filesystem::path pathFromUtf8(const std::string& s) {
    return std::filesystem::u8path(s);
}

std::string Engine::handle(const std::string& cmd, const Json& a) {
    if (cmd == "openPath") return openFile(pathFromUtf8(a["path"].asString()));
    if (cmd == "loadEnergies") return loadEnergies(a["spin"].asString());
    if (cmd == "loadCoefficients") {
        std::vector<int> mos;
        for (const auto& v : a["mos"].arr) mos.push_back(v.asInt());
        return loadCoefficients(mos);
    }
    if (cmd == "setFilter") return setFilter(a["filters"]);
    if (cmd == "getView") return getView(a["r0"].asInt(), a["n"].asInt(), a["c0"].asInt(), a["m"].asInt());
    if (cmd == "exportXlsx") return exportXlsx(pathFromUtf8(a["path"].asString()), a["blockSize"].asInt(5));
    throw std::runtime_error("未知的指令: " + cmd);
}

std::string Engine::openFile(const std::filesystem::path& p) {
    selectedMos_.clear();
    rows_.clear();
    filterReady_ = false;
    log_.open(p);

    std::string o = "{\"name\":";
    jsonAppendString(o, pathToUtf8(p.filename()));
    o += ",\"path\":";
    jsonAppendString(o, pathToUtf8(p));
    o += ",\"size\":" + std::to_string(log_.fileSize()) + ",\"spins\":{";
    for (const char* sp : {"alpha", "beta"}) {
        const auto& s = log_.sections(sp);
        if (sp[0] == 'b') o += ",";
        o += std::string("\"") + sp + "\":{\"energies\":" + (s.hasEnergies() ? "true" : "false") +
             ",\"coef\":" + (s.hasCoef() ? "true" : "false") + "}";
    }
    o += "}}";
    return o;
}

std::string Engine::loadEnergies(const std::string& spin) {
    log_.loadEnergies(spin);
    selectedMos_.clear();
    rows_.clear();
    filterReady_ = false;

    int homo = 0, lumo = 0;
    std::string o = "{\"spin\":\"" + spin + "\",\"mos\":[";
    bool first = true;
    for (const auto& e : log_.energies()) {
        if (!first) o += ',';
        first = false;
        o += "[" + std::to_string(e.idx) + ",\"" + std::string(1, e.type) + "\",";
        appendNum(o, e.hartree);
        o += ',';
        appendNum(o, e.ev);
        o += ']';
        if (e.type == 'O') homo = std::max(homo, e.idx);
        else if (e.type == 'V' && lumo == 0) lumo = e.idx;
    }
    o += "],\"homo\":" + std::to_string(homo) + ",\"lumo\":" + std::to_string(lumo) + "}";
    return o;
}

std::string Engine::loadCoefficients(const std::vector<int>& mos) {
    selectedMos_ = mos;
    std::sort(selectedMos_.begin(), selectedMos_.end());
    selectedMos_.erase(std::unique(selectedMos_.begin(), selectedMos_.end()), selectedMos_.end());
    rows_.clear();
    filterReady_ = false;

    log_.loadCoefficients(selectedMos_);

    // 資源摘要：每個原子可用的軌域（依基函數順序、去重）
    const auto& atoms = log_.atoms();
    std::vector<std::vector<uint32_t>> orbs(atoms.size());
    for (const auto& b : log_.basis()) {
        auto& v = orbs[b.atomSlot];
        if (std::find(v.begin(), v.end(), b.orbId) == v.end()) v.push_back(b.orbId);
    }

    std::string o = "{\"nBasis\":" + std::to_string(log_.basisCount()) + ",\"mos\":[";
    for (size_t i = 0; i < log_.coefMos().size(); ++i) {
        if (i) o += ',';
        o += std::to_string(log_.coefMos()[i]);
    }
    o += "],\"atoms\":[";
    for (size_t i = 0; i < atoms.size(); ++i) {
        if (i) o += ',';
        o += "{\"idx\":" + std::to_string(atoms[i].idx) + ",\"elem\":";
        jsonAppendString(o, atoms[i].elem);
        o += ",\"orbs\":[";
        for (size_t k = 0; k < orbs[i].size(); ++k) {
            if (k) o += ',';
            jsonAppendString(o, log_.orbName(orbs[i][k]));
        }
        o += "]}";
    }
    o += "]}";
    return o;
}

std::string Engine::setFilter(const Json& filters) {
    if (log_.coefMos().empty()) throw std::runtime_error("尚未讀取 MO 係數");

    struct F { int atom; std::vector<std::string> tokens; };
    std::vector<F> fl;
    for (const auto& kv : filters.obj) {
        F f;
        f.atom = std::atoi(kv.first.c_str());
        for (const auto& t : kv.second.arr) {
            std::string s = upper(t.asString());
            if (!s.empty() && std::find(f.tokens.begin(), f.tokens.end(), s) == f.tokens.end())
                f.tokens.push_back(std::move(s));
        }
        fl.push_back(std::move(f));
    }

    const auto& atoms = log_.atoms();
    const auto& basis = log_.basis();
    struct Item { int atom; int order; uint32_t bf; };
    std::vector<Item> items;
    items.reserve(basis.size());

    std::vector<const F*> perSlot(atoms.size(), nullptr);
    for (size_t s = 0; s < atoms.size(); ++s)
        for (const auto& f : fl)
            if (f.atom == atoms[s].idx) { perSlot[s] = &f; break; }

    for (uint32_t i = 0; i < basis.size(); ++i) {
        const F* f = perSlot[basis[i].atomSlot];
        if (!f) continue;  // 該原子不在名單 → 排除
        int order = 999;
        if (!f->tokens.empty()) {
            const std::string orb = upper(log_.orbName(basis[i].orbId));
            order = -1;
            for (size_t t = 0; t < f->tokens.size(); ++t)
                if (orb.find(f->tokens[t]) != std::string::npos) { order = static_cast<int>(t); break; }
            if (order < 0) continue;
        }
        items.push_back({atoms[basis[i].atomSlot].idx, order, i});
    }
    // 與 pandas sort_values(["Atom_num","_order"]) 相同：多鍵排序且穩定
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        return a.atom != b.atom ? a.atom < b.atom : a.order < b.order;
    });
    rows_.clear();
    rows_.reserve(items.size());
    for (const auto& it : items) rows_.push_back(it.bf);
    rows_.shrink_to_fit();
    filterReady_ = true;

    std::string o = "{\"rows\":" + std::to_string(rows_.size()) + ",\"cols\":[";
    for (size_t c = 0; c < log_.coefMos().size(); ++c) {
        int mo = log_.coefMos()[c];
        if (c) o += ',';
        o += "{\"mo\":" + std::to_string(mo) + ",\"label\":";
        jsonAppendString(o, moLabel(mo, log_.hartreeOf(mo)));
        o += "}";
    }
    o += "]}";
    return o;
}

std::string Engine::getView(int r0, int n, int c0, int m) const {
    if (!filterReady_) throw std::runtime_error("尚未套用過濾");
    size_t R = rows_.size(), C = log_.coefMos().size();
    size_t rs = static_cast<size_t>(std::max(0, r0)), cs = static_cast<size_t>(std::max(0, c0));
    size_t re = std::min(R, rs + static_cast<size_t>(std::clamp(n, 0, 500)));
    size_t ce = std::min(C, cs + static_cast<size_t>(std::clamp(m, 0, 200)));

    std::string o = "{\"r0\":" + std::to_string(rs) + ",\"c0\":" + std::to_string(cs) + ",\"rows\":[";
    for (size_t r = rs; r < re; ++r) {
        if (r > rs) o += ',';
        const BasisFn& b = log_.basis()[rows_[r]];
        const AtomInfo& at = log_.atoms()[b.atomSlot];
        o += "[" + std::to_string(at.idx) + ",";
        jsonAppendString(o, at.elem);
        o += ',';
        jsonAppendString(o, log_.orbName(b.orbId));
        o += ",[";
        for (size_t c = cs; c < ce; ++c) {
            if (c > cs) o += ',';
            double v;
            if (log_.coef(c, rows_[r], v)) appendNum(o, v);
            else o += "null";
        }
        o += "]]";
    }
    o += "]}";
    return o;
}

std::string Engine::exportXlsx(const std::filesystem::path& out, int blockSize) {
    if (!filterReady_ || rows_.empty()) throw std::runtime_error("沒有符合條件的資料可匯出");
    blockSize = std::clamp(blockSize, 1, 200);

    XlsxWriter x(out, {"Energies", "Coefficients"});

    // Sheet 1: Energies（選取的 MO，依 log 內順序）
    x.beginSheet({8, 8, 16, 16});
    x.beginRow();
    x.str(0, "MO", XlsxWriter::Header);
    x.str(1, "Type", XlsxWriter::Header);
    x.str(2, "Hartree", XlsxWriter::Header);
    x.str(3, "eV", XlsxWriter::Header);
    x.endRow();
    for (const auto& e : log_.energies()) {
        if (!std::binary_search(selectedMos_.begin(), selectedMos_.end(), e.idx)) continue;
        x.beginRow();
        x.num(0, e.idx);
        x.str(1, std::string(1, e.type));
        x.num(2, e.hartree);
        x.num(3, e.ev, XlsxWriter::Num6);
        x.endRow();
    }
    x.endSheet();

    // Sheet 2: Coefficients（每 blockSize 個 MO 一組，各組自帶表頭，組間空一列）
    std::vector<double> widths{8, 8, 12};
    for (int i = 0; i < blockSize; ++i) widths.push_back(24);
    x.beginSheet(widths);
    const auto& mos = log_.coefMos();
    for (size_t b0 = 0; b0 < mos.size(); b0 += static_cast<size_t>(blockSize)) {
        size_t b1 = std::min(mos.size(), b0 + static_cast<size_t>(blockSize));
        x.beginRow();
        x.str(0, "Atom", XlsxWriter::Header);
        x.str(1, "Elem", XlsxWriter::Header);
        x.str(2, "Orbital", XlsxWriter::Header);
        for (size_t c = b0; c < b1; ++c)
            x.str(static_cast<int>(3 + c - b0), moLabel(mos[c], log_.hartreeOf(mos[c])), XlsxWriter::Header);
        x.endRow();
        for (uint32_t bf : rows_) {
            const BasisFn& b = log_.basis()[bf];
            const AtomInfo& at = log_.atoms()[b.atomSlot];
            x.beginRow();
            x.num(0, at.idx);
            x.str(1, at.elem);
            x.str(2, log_.orbName(b.orbId));
            for (size_t c = b0; c < b1; ++c) {
                double v;
                if (log_.coef(c, bf, v)) x.num(static_cast<int>(3 + c - b0), v, XlsxWriter::Coef5);
            }
            x.endRow();
        }
        x.skipRow();
    }
    x.endSheet();
    x.finish();

    std::error_code ec;
    auto bytes = std::filesystem::file_size(out, ec);
    std::string o = "{\"path\":";
    jsonAppendString(o, pathToUtf8(out));
    o += ",\"rows\":" + std::to_string(rows_.size()) + ",\"mos\":" + std::to_string(mos.size()) +
         ",\"bytes\":" + std::to_string(ec ? 0 : bytes) + "}";
    return o;
}

}  // namespace mo
