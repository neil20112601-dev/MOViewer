import asyncio, sys
from playwright.async_api import async_playwright
scheme = sys.argv[1] if len(sys.argv) > 1 else "light"
async def main():
    async with async_playwright() as p:
        b = await p.chromium.launch(executable_path="/usr/bin/google-chrome", args=["--no-sandbox"])
        pg = await b.new_page(viewport={"width":1280,"height":800}, color_scheme=scheme)
        errs = []
        pg.on("console", lambda m: errs.append(m.text) if m.type in ("error","warning") else None)
        pg.on("pageerror", lambda e: errs.append("PAGEERROR "+str(e)))
        await pg.goto("file:///home/claude/MOViewer/ui/index.html")
        await pg.screenshot(path=f"/tmp/ui_{scheme}_1.png")
        await pg.click("#btnPick"); await pg.wait_for_selector("#s2.on"); await pg.wait_for_timeout(300)
        await pg.screenshot(path=f"/tmp/ui_{scheme}_2.png")
        await pg.click("#btnLoadCoef"); await pg.wait_for_selector("#s3.on")
        await pg.fill("#gTok", "S,P,D"); await pg.click("#btnGTok")
        await pg.click("tr[data-k='1'] .exp")
        await pg.screenshot(path=f"/tmp/ui_{scheme}_3.png")
        await pg.click("#btnApply"); await pg.wait_for_selector("#s4.on"); await pg.wait_for_timeout(500)
        await pg.screenshot(path=f"/tmp/ui_{scheme}_4.png")
        await pg.evaluate("document.getElementById('grid').scrollTo(400, 300)"); await pg.wait_for_timeout(600)
        await pg.screenshot(path=f"/tmp/ui_{scheme}_4b.png")
        print("console problems:", errs)
        await b.close()
asyncio.run(main())
