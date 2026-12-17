"""把 C++ 核心的輸出與使用者原始 Python（GaussianMOParser）逐項比對。"""
import builtins, io, json, math, os, subprocess, sys, types, contextlib, tempfile
import pandas as pd, openpyxl

# 以 stub 取代 colab，載入使用者原始碼（不改動其內容）
src = open("/mnt/user-data/uploads/dc0918af-attachment.txt", encoding="utf-8").read()
colab = types.ModuleType("google.colab")
class _D:  # drive.mount
    @staticmethod
    def mount(*a, **k): pass
colab.files = None; colab.drive = _D
sys.modules["google"] = types.ModuleType("google"); sys.modules["google.colab"] = colab
ns = {"__name__": "ref"}
exec(compile(src, "user_py", "exec"), ns)
Parser = ns["GaussianMOParser"]

def cpp(cmds):
    p = subprocess.run(["/tmp/core_cli"], input="\n".join(c for c in cmds) + "\n", capture_output=True, text=True)
    outs = p.stdout.strip().split("\n")
    assert len(outs) == len(cmds), p.stdout + p.stderr
    for o in outs:
        assert not o.startswith("ERROR"), o
    return [json.loads(o) for o in outs]

def run_case(log, spin, sel, filters):
    ok = True
    # ── Python 參考 ──
    P = Parser()
    P.lines = [l.replace("Coefficients:", "Coefficients") for l in open(log, encoding="utf-8", newline=None).read().splitlines()]
    builtins.input = lambda *a: spin
    with contextlib.redirect_stdout(io.StringIO()):
        assert P.parse_energies()
        P.parse_coefficients(set(sel))
    P.original_filename = os.path.basename(log)
    flt = {k: [t.upper() for t in v] for k, v in filters.items()}
    cwd = os.getcwd(); tmp = tempfile.mkdtemp(); os.chdir(tmp)
    with contextlib.redirect_stdout(io.StringIO()):
        P.save_to_excel([d for d in P.mo_data if d["MO"] in set(sel)], flt)
    ref_xlsx = os.path.join(tmp, f"gaussian_analysis_results_{os.path.splitext(os.path.basename(log))[0]}.xlsx")
    os.chdir(cwd)

    # ── C++ ──
    out_x = os.path.join(tmp, "cpp.xlsx")
    r = cpp([f'openPath {json.dumps({"path": log})}',
             f'loadEnergies {json.dumps({"spin": spin})}',
             f'loadCoefficients {json.dumps({"mos": sel})}',
             f'setFilter {json.dumps({"filters": {k: v for k, v in filters.items()}})}',
             f'getView {json.dumps({"r0": 0, "n": 500, "c0": 0, "m": 200})}',
             f'exportXlsx {json.dumps({"path": out_x, "blockSize": 5})}'])
    en, co, flt_r, view, exp = r[1], r[2], r[3], r[4], r[5]

    # 能量
    ref_en = [(d["MO"], d["Type"], d["Hartree"], d["eV"]) for d in P.mo_data]
    got_en = [tuple(x) for x in en["mos"]]
    if ref_en != got_en: ok = False; print("  ✗ 能量不一致", ref_en[:2], got_en[:2])

    # 未過濾的係數：逐 MO、逐列比對（順序、原子、元素、軌域、數值）
    ref_c = {m: [(int(x["AtomIdx"]), x["Elem"], x["Orb"], x["Val"]) for x in P.coefficients[m]] for m in P.coefficients}
    allflt = {str(a["idx"]): [] for a in co["atoms"]}
    v_all = cpp([f'openPath {json.dumps({"path": log})}', f'loadEnergies {json.dumps({"spin": spin})}',
                 f'loadCoefficients {json.dumps({"mos": sel})}', f'setFilter {json.dumps({"filters": allflt})}',
                 f'getView {json.dumps({"r0": 0, "n": 500, "c0": 0, "m": 200})}'])[-1]
    cols = co["mos"]
    for ci, m in enumerate(cols):
        got = [(r_[0], r_[1], r_[2], r_[3][ci]) for r_ in v_all["rows"]]
        if got != ref_c[m]: ok = False; print(f"  ✗ MO {m} 係數不一致")
    if sorted(cols) != sorted(m for m in ref_c if ref_c[m]): ok = False; print("  ✗ MO 集合不一致")

    # 過濾 + 排序後的 Excel：重建「每個 MO 欄位 → [(Atom,Elem,Orbital,val)...]」
    dfp = pd.read_excel(ref_xlsx, sheet_name="Coefficients")
    ref_cols = {}
    for c in dfp.columns:
        if str(c).startswith("MO "):
            sub = dfp[["Atom", "Elem", "Orbital", c]].dropna(subset=[c])
            ref_cols[c] = [(int(a), e, o, float(v)) for a, e, o, v in sub.itertuples(index=False)]
    ws = openpyxl.load_workbook(out_x)["Coefficients"]
    got_cols, cur = {}, None
    for row in ws.iter_rows(values_only=True):
        if row[0] is None: cur = None; continue
        if row[0] == "Atom": cur = [(i, h) for i, h in enumerate(row) if i >= 3 and h]; 
        else:
            for i, h in cur: got_cols.setdefault(h, []).append((int(row[0]), row[1], row[2], float(row[i])))
    def expected_order(m):
        rows = [r for r in ref_c[m] if str(r[0]) in flt]
        def key(r):
            t = flt[str(r[0])]
            o = 999
            for i, tok in enumerate(t):
                if tok in r[2].upper(): o = i; break
            return (r[0], o)
        rows = [r for r in rows if not flt[str(r[0])] or any(tok in r[2].upper() for tok in flt[str(r[0])])]
        return sorted(rows, key=key)   # python sorted 為穩定排序
    for lbl in got_cols:
        mid = int(lbl.split()[1])
        if [(a, e, o, v) for a, e, o, v in got_cols[lbl]] != expected_order(mid): ok = False; print("  ✗ 排序不符預期", lbl); break
    if {k: sorted(v) for k, v in ref_cols.items()} != {k: sorted(v) for k, v in got_cols.items()}:
        ok = False; print("  ✗ 匯出係數不一致"); 
        for k in ref_cols:
            if ref_cols[k] != got_cols.get(k):
                a, b = ref_cols[k], got_cols.get(k) or []
                i = next((i for i in range(min(len(a), len(b))) if a[i] != b[i]), None)
                print("    first diff in", k, "len", len(a), len(b), "idx", i, a[i] if i is not None else None, b[i] if i is not None else None); break
    # 預覽 view 與匯出一致
    for ci, c in enumerate(flt_r["cols"]):
        gv = [(r_[0], r_[1], r_[2], r_[3][ci]) for r_ in view["rows"]]
        if gv != got_cols[c["label"]]: ok = False; print("  ✗ view 與匯出不一致", c["label"]); break
    # 能量頁
    dfe = pd.read_excel(ref_xlsx, sheet_name="Energies"); wse = openpyxl.load_workbook(out_x)["Energies"]
    rows_e = list(wse.iter_rows(min_row=2, values_only=True))
    if [tuple(r_) for r_ in dfe.itertuples(index=False)] != [tuple(r_) for r_ in rows_e]: ok = False; print("  ✗ Energies sheet 不一致")
    print(("  ✓" if ok else "  ✗"), f"{os.path.basename(log)} {spin} MO×{len(cols)} 列={flt_r['rows']} xlsx={exp['bytes']}B")
    return ok

F = {"1": ["S", "P"], "2": ["D 0", "F", "S"], "5": [], "4": ["2S"]}
good = True
good &= run_case("/tmp/uhf.log", "alpha", list(range(28, 40)) + [1, 2], F)
good &= run_case("/tmp/uhf.log", "beta", [33, 34, 35], {"2": ["D"], "1": ["PX", "PZ"]})
good &= run_case("/tmp/rhf_crlf.log", "alpha", list(range(1, 66)), F)
good &= run_case("/tmp/rhf_nocolon.log", "alpha", [31, 32, 33, 34], {"1": [], "2": [], "3": [], "4": [], "5": []})
print("ALL PASS" if good else "FAILED"); sys.exit(0 if good else 1)
