"""Run with Playwright and Chrome. Only the local static site is opened."""

from pathlib import Path

from playwright.sync_api import sync_playwright


site = Path(__file__).resolve().parents[1] / "site"
screens = ("accounts", "notifications", "status", "system")


def check_page(page, name, width):
    page.goto((site / f"{name}.html").as_uri())
    page.evaluate("""async () => {
        for (const image of document.images) {
            image.loading = 'eager';
            await image.decode();
        }
    }""")
    assert page.evaluate("document.documentElement.scrollWidth <= innerWidth"), (name, width)
    assert not page.evaluate("""[...document.querySelectorAll('a[href^="#"]')]
        .some(a => !document.getElementById(a.hash.slice(1)))"""), name
    if name == "index":
        assert page.locator(".shots .accounts").is_visible()
        for screen in screens:
            page.locator(f'label[for="{screen}"]').click()
            assert page.locator(".shots a:visible").count() == 1
            assert page.locator(f".shots .{screen}").is_visible()
        page.locator("#system").focus()
        page.keyboard.press("ArrowLeft")
        assert page.locator(".shots .status").is_visible()
        page.locator('label[for="accounts"]').click()
    if name == "guide":
        assert page.locator(".guide-shot img").count() == 5
        page.locator('.chapters a[href="#system"]').click()
        assert page.url.endswith("#system")
    if name != "support" and width in (1440, 390):
        page.evaluate("window.scrollTo(0, 0)")
        page.screenshot(path=f"site-preview/{name}-{width}.png")


if __name__ == "__main__":
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(channel="chrome")
        page = browser.new_page()
        errors = []
        page.on("pageerror", lambda error: errors.append(str(error)))
        for width in (1440, 1024, 881, 768, 390, 320):
            page.set_viewport_size({"width": width, "height": 930})
            for name in ("index", "guide", "support"):
                check_page(page, name, width)
            print(f"Checked the gallery, guide and support page at {width}px")
        browser.close()
        assert not errors, errors
