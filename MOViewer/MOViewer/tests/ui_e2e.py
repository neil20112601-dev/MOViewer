"""UI 的 JS <-> 真正的 C++ 引擎（core_cli）端對端測試：用假的 chrome.webview 橋接。"""
import asyncio, json, os, sys
from playwright.async_api import async_playwright

LOG = "/tmp/uhf.log"; OUT = "/tmp/e2e.xlsx"
if os.path.exists(OUT): os.remove(OUT)

async def main():
    proc = await asyncio.create_subprocess_exec("/tmp/core_cli", stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE)
    lock = asyncio.Lock()
    async def engine(cmd, args):
        async with lock:
            proc.stdin.write(f"{cmd} {json.dumps(args)}\n".encode()); await proc.stdin.drain()
            return (await proc.stdout.readline()).decode().strip()
    async def host_call(msg_json):
        m = json.loads(msg_json); cmd = m["cmd"]
        if cmd in ("pickLog", "dropFile"): cmd, args = "openPath", {"path": LOG}
        elif cmd == "export": cmd, args = "exportXlsx", {"path": OUT, "blockSize": m["blockSize"]}
        elif cmd == "reveal": return json.dumps({"id": m["id"], "ok": True, "data": {}})
        else: args = m
        out = await engine(cmd, args)
        if out.startswith("ERROR "): return json.dumps({"id": m["id"], "ok": False, "error": out[6:]})
        return json.dumps({"id": m["id"], "ok": True, "mem": 9000, "data": json.loads(out)})

    async with async_playwright() as p:
        b = await p.chromium.launch(executable_path="/usr/bin/google-chrome", args=["--no-sandbox"])
        pg = await b.new_page(viewport={"width": 1280, "height": 800})
        errs = []; pg.on("pageerror", lambda e: errs.append(str(e))); pg.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        await pg.expose_function("hostCall", host_call)
        await pg.add_init_script("""(() => { const ls = new EventTarget(); window.chrome = {webview: {
          addEventListener: (t, f) => ls.addEventListener(t, f),
          postMessage: async m => { const r = JSON.parse(await window.hostCall(JSON.stringify(m))); const ev = new Event('message'); ev.data = r; ls.dispatchEvent(ev); },
          postMessageWithAdditionalObjects(m) { return this.postMessage(m); } }}; })();""")
        await pg.goto("file:///home/claude/MOViewer/ui/index.html")
        assert await pg.is_hidden("#demo"), "不應進入示範模式"
        await pg.click("#btnPick"); await pg.wait_for_selector("#s2.on")
        n_rows = await pg.locator("#mobody tr").count(); print("MO 列數:", n_rows, "| 子標題:", await pg.inner_text("#s2sub"))
        print("已選:", await pg.inner_text("#selcount"))
        await pg.fill("#rangeIn", "30-36"); await pg.click("#btnRange"); print("套用範圍後:", await pg.inner_text("#selcount"))
        await pg.click("#btnLoadCoef"); await pg.wait_for_selector("#s3.on")
        print("原子列:", await pg.locator("#atombody tr").count(), "| 元素 chips:", (await pg.inner_text("#elchips")).replace("\n", " "))
        await pg.fill("#atomQ", "Co, 1"); await pg.click("#btnMatch")
        await pg.fill("#gTok", "D 0,F,S"); await pg.click("#btnGTok")
        print("已選原子:", await pg.inner_text("#atomcount"))
        await pg.click("#btnApply"); await pg.wait_for_selector("#s4.on"); await pg.wait_for_timeout(500)
        print("預覽:", await pg.inner_text("#s4sub"))
        first = await pg.evaluate("[...document.querySelectorAll('.grow')].slice(0,3).map(r => r.innerText.replace(/\\n/g,' '))"); print("前三列:", first)
        await pg.screenshot(path="/tmp/ui_e2e_4.png")
        await pg.fill("#blk", "3"); await pg.click("#btnExport"); await pg.wait_for_selector(".toast"); await pg.wait_for_timeout(300)
        print("toast:", await pg.inner_text(".toast"))
        print("xlsx 存在:", os.path.exists(OUT), os.path.getsize(OUT) if os.path.exists(OUT) else 0)
        print("JS 錯誤:", errs)
        await b.close()
    proc.stdin.close(); await proc.wait()
asyncio.run(main())
