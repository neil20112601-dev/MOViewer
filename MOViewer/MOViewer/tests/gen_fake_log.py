"""產生擬真的 Gaussian pop=full 片段，用來測試解析器（不是真實量化計算結果）。"""
import random, sys

def basis(kind):
    out = []  # (atomIdx, elem, [orbitals])
    s = ["1S","2S","3S"]; p = ["PX","PY","PZ"]
    def light(i, e):
        o = ["1S","2S"]
        for n in (3,4): o += [f"{n}{x}" for x in p]
        o += ["5S"] + [f"6{x}" for x in p] + ["7D 0","7D+1","7D-1","7D+2","7D-2"]
        return (i, e, o)
    def metal(i, e):
        o = ["1S","2S","3S"] + [f"{n}{x}" for n in (4,5) for x in p] + ["6D 0","6D+1","6D-1","6D+2","6D-2"]
        o += ["7F 0","7F+1","7F-1","7F+2","7F-2","7F+3","7F-3"]
        return (i, e, o)
    def hyd(i, e):
        return (i, e, ["1S","2S"] + [f"3{x}" for x in p])
    return [light(1,"O"), metal(2,"Co"), hyd(3,"H"), hyd(4,"H"), light(5,"N")]

def fmt_block(spin_title, rows, nmo, rng, colon, eols):
    lines = [f" {spin_title}{':' if colon else ''}"]
    for b0 in range(0, nmo, 5):
        ids = list(range(b0+1, min(b0+5, nmo)+1))
        lines.append("".join(f"{i:>10d}" if k else f"{i:>28d}" for k,i in enumerate(ids)))
        lines.append("".join(f"{'(A)--O' if i<=nmo//2 else '(A)--V':>10s}" if k else f"{'(A)--O' if i<=nmo//2 else '(A)--V':>28s}" for k,i in enumerate(ids)))
        lines.append("     Eigenvalues -- " + "".join(f"{-30+i*0.7:>10.5f}" for i in ids))
        for r,(ai,el,orb,first) in enumerate(rows, start=1):
            head = f"{r:>4d} {ai:>2d} {el:>2s}  {orb:<5s}" if first else f"{r:>4d}        {orb:<5s}"
            lines.append(head + "".join(f"{rng.uniform(-1,1)*rng.choice([1,0.1,0.01]):>10.5f}" for _ in ids))
    return lines

def make(path, uhf, colon, crlf, seed):
    rng = random.Random(seed)
    at = basis(0)
    rows = []
    for ai, el, orbs in at:
        for k,o in enumerate(orbs):
            rows.append((ai, el, o, k==0))
    nmo = len(rows)
    L = ["  junk first job", " Orbital energies and kinetic energies (alpha):", "      1   O  -1.00000  2.0", "",
         (" Alpha Molecular Orbital Coefficients:" if uhf else " Molecular Orbital Coefficients:"), "   bogus first job", " Density Matrix:", ""]
    for job in range(1):
        spins = ["alpha","beta"] if uhf else ["alpha"]
        for sp in spins:
            L.append(f" Orbital energies and kinetic energies ({sp}):")
            L.append("  Orbital   Energy    Kinetic")
            for i in range(1, nmo+1):
                L.append(f"{i:>7d}         {'O' if i<=nmo//2 else 'V'}  {-30+i*0.7:>10.5f}  {rng.uniform(0,3):>10.5f}")
            L.append("")
            title = f"{sp.capitalize()} Molecular Orbital Coefficients" if uhf else "Molecular Orbital Coefficients"
            L += fmt_block(title, rows, nmo, rng, colon, None)
        L += [" Density Matrix:", "  1  2.0", " Standard orientation:", "ignored  1.00000"]
    eol = "\r\n" if crlf else "\n"
    with open(path, "w", newline="") as f: f.write(eol.join(L) + eol)
    return nmo, len(rows)

if __name__ == "__main__":
    print(make("/tmp/uhf.log", True, True, False, 1))
    print(make("/tmp/rhf_crlf.log", False, True, True, 2))
    print(make("/tmp/rhf_nocolon.log", False, False, False, 3))
