#!/usr/bin/env python3
"""Headless mobile GUI test for Hyperpix (Firefox + geckodriver, no external deps).

Boots the server, logs in through the real UI at a phone viewport (390x844) and
checks: no horizontal overflow of the page or the top navbar, and the off-canvas
sidebar closes when a tab is tapped. Skips cleanly when Firefox/geckodriver are
unavailable. Run by CTest as `hyperpix_mobile_gui_tests <hyperpix-binary>`.
"""

import base64
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

BINARY = sys.argv[1] if len(sys.argv) > 1 else "build-agent/hyperpix"


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class WebDriver:
    def __init__(self, base):
        self.base = base
        self.session = None

    def call(self, method, path, body=None):
        data = json.dumps(body).encode() if body is not None else None
        request = urllib.request.Request(self.base + path, data=data, method=method)
        if data is not None:
            request.add_header("Content-Type", "application/json")
        try:
            response = urllib.request.urlopen(request, timeout=30)
            return json.loads(response.read() or b"{}")
        except urllib.error.HTTPError as error:
            raise RuntimeError(error.read().decode())

    def start(self, binary=None, headless=True):
        # headless Firefox clamps the window to ~500 CSS px; the layout checks
        # run at that width (still within the mobile media query).
        options = {"args": (["-headless"] if headless else []) + ["-width", "390", "-height", "844"]}
        # /usr/bin/firefox is a wrapper script on some distros; geckodriver
        # rejects it as an explicit binary, so only pass a real executable.
        if binary and os.path.isfile(binary):
            with open(binary, "rb") as handle:
                if handle.read(2) != b"#!":
                    options["binary"] = binary
        result = self.call("POST", "/session", {
            "capabilities": {"alwaysMatch": {"browserName": "firefox", "moz:firefoxOptions": options}}
        })
        self.session = result["value"]["sessionId"]

    def stop(self):
        if self.session:
            try:
                self.call("DELETE", f"/session/{self.session}")
            except Exception:
                pass
            self.session = None

    def _element(self, value):
        return value.get("element-6066-11e4-a52e-4f735466cecf", value)

    def find(self, css):
        result = self.call("POST", f"/session/{self.session}/element", {"using": "css selector", "value": css})
        return self._element(result["value"])

    def send(self, css, text):
        element = self.find(css)
        self.call("POST", f"/session/{self.session}/element/{element}/value", {"text": text, "value": list(text)})

    def click(self, css):
        element = self.find(css)
        self.call("POST", f"/session/{self.session}/element/{element}/click", {})

    def url(self, value):
        self.call("POST", f"/session/{self.session}/url", {"url": value})

    def current_url(self):
        return self.call("GET", f"/session/{self.session}/url")["value"]

    def rect(self, width, height):
        self.call("POST", f"/session/{self.session}/window/rect", {"width": width, "height": height})

    def script(self, source):
        return self.call("POST", f"/session/{self.session}/execute/sync", {"script": source, "args": []})["value"]

    def screenshot(self):
        return base64.b64decode(self.call("GET", f"/session/{self.session}/screenshot")["value"])


def check(condition, message):
    if not condition:
        raise AssertionError(message)
    print(f"  ok: {message}")


def wait_until(predicate, message, timeout=15.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            if predicate():
                return
        except Exception:
            pass
        time.sleep(0.2)
    raise AssertionError(message)


def main():
    geckodriver = shutil.which("geckodriver") or ("/snap/bin/geckodriver" if os.path.exists("/snap/bin/geckodriver") else None)
    firefox = (shutil.which("firefox") or shutil.which("firefox-esr")
               or ("/usr/bin/firefox" if os.path.exists("/usr/bin/firefox") else None))
    if not geckodriver or not firefox:
        print("SKIP: firefox/geckodriver not available")
        return

    root = tempfile.mkdtemp(prefix="hyperpix_mobile_")
    data = os.path.join(root, "data")
    collection = os.path.join(root, "collection")
    userdata = os.path.join(root, "userdata")
    os.makedirs(collection, exist_ok=True)
    os.makedirs(userdata, exist_ok=True)
    env = dict(os.environ, HYPERPIX_DATA_DIR=data, HYPERPIX_SEED_DEMO="0")

    # hyperpix creates no account by itself: add the administrator explicitly.
    created = subprocess.run(
        [BINARY, "user", "add", "--db", os.path.join(data, "db"),
         "--email", "admin@hyperpix.local", "--mediadir", collection, "--datadir", userdata, "--admin"],
        env=env, capture_output=True, text=True)
    check(created.returncode == 0, f"admin CLI: {created.stderr.strip() or created.stdout.strip()}")

    wd_port = free_port()
    gecko = subprocess.Popen([geckodriver, "--port", str(wd_port)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    os.environ.setdefault("MOZ_HEADLESS", "1")
    app_port = free_port()
    log_path = os.path.join(root, "server.log")
    log = open(log_path, "w")
    server = subprocess.Popen([BINARY, "serve", "--db", os.path.join(data, "db"),
                               "--listen", f"127.0.0.1:{app_port}"],
                              env=env, stdout=log, stderr=subprocess.STDOUT)
    base = f"http://127.0.0.1:{app_port}"
    wd = WebDriver(f"http://127.0.0.1:{wd_port}")
    try:
        # wait for both servers
        wait_until(lambda: urllib.request.urlopen(base + "/api/health", timeout=3).status == 200, "hyperpix ready")

        # the new administrator chooses a password on the welcome page
        welcome = urllib.parse.urlencode(
            {"email": "admin@hyperpix.local", "password": "admin123", "confirm": "admin123"}).encode()
        urllib.request.urlopen(
            urllib.request.Request(base + "/auth/welcome", data=welcome,
                                   headers={"Content-Type": "application/x-www-form-urlencoded"}),
            timeout=5).read()

        wait_until(lambda: wd.call("GET", "/status")["value"]["ready"], "geckodriver ready")
        wd.start(firefox)
        wd.rect(390, 844)

        # mobile login through the real form
        wd.url(base + "/auth/login")
        wd.send("input[name=email]", "admin@hyperpix.local")
        wd.send("input[name=password]", "admin123")
        wd.click("button[type=submit]")
        wait_until(lambda: wd.current_url().endswith("/photos"), "login redirects to /photos")
        width = wd.script("return window.innerWidth")
        check(True, f"mobile login works (viewport width {width}px)")

        # the top bar must never overflow the viewport
        page_overflow = wd.script(
            "return Math.max(document.documentElement.scrollWidth, document.body.scrollWidth) - window.innerWidth")
        check(page_overflow <= 1, f"no horizontal page overflow (delta={page_overflow}px)")
        nav_overflow = wd.script(
            "const a=document.querySelector('.navbar-actions');"
            "if(!a) return 0;"
            "return Math.round(Math.max(...[...a.children].map(c=>c.getBoundingClientRect().right)) - window.innerWidth)")
        check(nav_overflow <= 1, f"navbar buttons fit inside the viewport (delta={nav_overflow}px)")
        search_ok = wd.script(
            "const s=document.querySelector('.searchbar'); if(!s) return false;"
            "const r=s.getBoundingClientRect(); return r.left >= 0 && r.right <= window.innerWidth + 1;")
        check(bool(search_ok), "search bar fits inside the viewport")

        # the off-canvas sidebar opens and closes again when a tab is tapped
        check(not wd.script("return document.body.classList.contains('sidebar-open')"), "sidebar starts closed")
        wd.click(".mobile-menu")
        check(wd.script("return document.body.classList.contains('sidebar-open')"), "menu button opens the sidebar")
        wd.click(".nav-item")
        wait_until(lambda: not wd.script("return document.body.classList.contains('sidebar-open')"),
                   "sidebar closes after tapping a tab")
        check(True, "sidebar hides when a tab is clicked on mobile")

        # Regression: the hamburger must keep working after an hx-boost swap.
        wait_until(lambda: bool(wd.script("return !!document.querySelector('.mobile-menu')")),
                   "new page has its sidebar button")
        wd.script("document.querySelector('.mobile-menu').click()")
        check(wd.script("return document.body.classList.contains('sidebar-open')"),
              "sidebar reopens after a tab click (delegated handler survives hx-boost)")
        wd.script("document.querySelector('.mobile-menu').click()")
        check(not wd.script("return document.body.classList.contains('sidebar-open')"),
              "sidebar toggles closed again")

        # HTMX must still drive navigation under the Content-Security-Policy
        # (a full page reload would reset the marker).
        check(bool(wd.script("return typeof window.htmx !== 'undefined'")), "htmx loads under the CSP")
        wd.script("window.__marker=1")
        wd.script("document.querySelector('a[href=\"/favorites\"]').click()")
        wait_until(lambda: wd.current_url().endswith("/favorites"), "boosted navigation to /favorites")
        check(wd.script("return window.__marker") == 1, "navigation was an HTMX swap, not a reload")

        png = wd.screenshot()
        for target in (os.path.join(root, "mobile.png"), "/tmp/hyperpix_mobile_last.png"):
            with open(target, "wb") as handle:
                handle.write(png)
        print(f"screenshot: /tmp/hyperpix_mobile_last.png")
        print("ALL MOBILE GUI CHECKS PASSED")
    finally:
        wd.stop()
        server.terminate()
        gecko.terminate()
        try:
            server.wait(timeout=10)
        except subprocess.TimeoutExpired:
            server.kill()
        gecko.wait(timeout=10)
        log.close()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    main()
