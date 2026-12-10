#!/usr/bin/env python3
"""End-to-end infinite-scroll test for Hyperpix (Firefox + geckodriver).

Boots the real server with more pictures than one timeline page, spread over two
days, logs in through the real UI and scrolls the inner `#content` pane. This is
the regression guard for the whole infinite-scroll mechanism:

  * the timeline scrolls inside `#content` (the window never scrolls), so the
    sentinel has to re-fire on every scroll instead of loading one batch and
    stalling;
  * a day that continues on the next page appends its tiles into the *same*
    grid, with no repeated date header and no client script;
  * a page that opens a new day appends its section out of band to `#timeline`;
  * each date header shows the day's true count up front.

Skips cleanly when Firefox/geckodriver are unavailable.
Run by CTest as `hyperpix_infinite_scroll_tests <hyperpix-binary>`.
"""

import datetime
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from test_mobile_gui import WebDriver, check, free_port, wait_until  # noqa: E402

BINARY = sys.argv[1] if len(sys.argv) > 1 else "build-agent/hyperpix"
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASE_JPEG = os.path.join(REPO_ROOT, "test_data", "fixtures", "exif_small.jpg")

# Keep in sync with k_page_size in src/app.cpp.
PAGE_SIZE = 60
DAY_A = PAGE_SIZE          # newest day: exactly one full page
DAY_B = PAGE_SIZE + 3      # next day: one full page plus a short continuation


def jpeg_on_day(day_offset, second):
    """A copy of the reference JPEG whose EXIF capture date is shifted by
    `day_offset` days and whose clock is moved by `second` seconds, so every
    copy is distinct and the scan groups them into known timeline days."""
    data = bytearray(open(BASE_JPEG, "rb").read())
    for match in list(re.finditer(rb"\d{4}:\d{2}:\d{2} \d{2}:\d{2}:\d{2}", bytes(data))):
        stamp = datetime.datetime.strptime(match.group().decode(), "%Y:%m:%d %H:%M:%S")
        stamp = stamp.replace(second=0) - datetime.timedelta(days=day_offset) + datetime.timedelta(seconds=second)
        shifted = stamp.strftime("%Y:%m:%d %H:%M:%S").encode()
        data[match.start():match.start() + len(shifted)] = shifted
    return bytes(data)


def main():
    geckodriver = shutil.which("geckodriver") or (
        "/snap/bin/geckodriver" if os.path.exists("/snap/bin/geckodriver") else None
    )
    firefox = (
        shutil.which("firefox")
        or shutil.which("firefox-esr")
        or ("/usr/bin/firefox" if os.path.exists("/usr/bin/firefox") else None)
    )
    if not geckodriver or not firefox:
        print("SKIP: firefox/geckodriver not available")
        return

    root = tempfile.mkdtemp(prefix="hyperpix_scroll_")
    data = os.path.join(root, "data")
    collection = os.path.join(root, "collection")
    userdata = os.path.join(root, "userdata")
    os.makedirs(collection, exist_ok=True)
    os.makedirs(userdata, exist_ok=True)
    for i in range(DAY_A):
        with open(os.path.join(collection, f"a_{i:03d}.jpg"), "wb") as handle:
            handle.write(jpeg_on_day(0, i))
    for i in range(DAY_B):
        with open(os.path.join(collection, f"b_{i:03d}.jpg"), "wb") as handle:
            handle.write(jpeg_on_day(1, i))

    env = dict(os.environ, HYPERPIX_DATA_DIR=data, HYPERPIX_SEED_DEMO="0")
    created = subprocess.run(
        [BINARY, "user", "add", "--db", os.path.join(data, "db"),
         "--email", "scroll@hyperpix.local", "--mediadir", collection, "--datadir", userdata],
        env=env, capture_output=True, text=True,
    )
    check(created.returncode == 0, f"user add CLI: {created.stderr.strip() or created.stdout.strip()}")
    check(f"{DAY_A + DAY_B} imported asset" in created.stdout,
          f"all {DAY_A + DAY_B} pictures are indexed: {created.stdout.strip()}")
    passwd = subprocess.run(
        [BINARY, "user", "passwd", "--db", os.path.join(data, "db"),
         "--email", "scroll@hyperpix.local", "--password", "scroll123"],
        env=env, capture_output=True, text=True,
    )
    check(passwd.returncode == 0, f"user passwd CLI: {passwd.stderr.strip() or passwd.stdout.strip()}")

    wd_port = free_port()
    gecko = subprocess.Popen([geckodriver, "--port", str(wd_port)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    os.environ.setdefault("MOZ_HEADLESS", "1")
    app_port = free_port()
    log_path = os.path.join(root, "server.log")
    log = open(log_path, "w")
    server = subprocess.Popen(
        [BINARY, "serve", "--db", os.path.join(data, "db"), "--listen", f"127.0.0.1:{app_port}"],
        env=env, stdout=log, stderr=subprocess.STDOUT,
    )
    base = f"http://127.0.0.1:{app_port}"
    wd = WebDriver(f"http://127.0.0.1:{wd_port}")
    try:
        wait_until(lambda: urllib.request.urlopen(base + "/api/health", timeout=3).status == 200, "hyperpix ready")
        wait_until(lambda: wd.call("GET", "/status")["value"]["ready"], "geckodriver ready")
        wd.start(firefox)
        wd.rect(1280, 900)

        wd.url(base + "/auth/login")
        wd.send("input[name=email]", "scroll@hyperpix.local")
        wd.send("input[name=password]", "scroll123")
        wd.click("button[type=submit]")
        wait_until(lambda: wd.current_url().endswith("/photos"), "login redirects to /photos")

        def tiles():
            return wd.script("return document.querySelectorAll('#timeline .asset-tile').length")

        def header_counts():
            return wd.script(
                "return [...document.querySelectorAll('#timeline .timeline-date span')]"
                ".map(s => s.textContent.replace(/,/g, ''))")

        def scroll_to_bottom():
            wd.script("const c=document.querySelector('#content'); c.scrollTop=c.scrollHeight;")
            return tiles()

        # The first page is capped at k_page_size; the rest needs scrolling.
        wait_until(lambda: tiles() == PAGE_SIZE, f"first page holds exactly {PAGE_SIZE} pictures")
        check(header_counts() == [str(DAY_A)],
              f"the first day shows its full count up front (got {header_counts()})")

        # The timeline scrolls inside #content, not the window: scroll that pane
        # and make sure the sentinel keeps fetching until every picture is shown.
        wait_until(lambda: scroll_to_bottom() >= DAY_A + DAY_B,
                   "scrolling the inner pane loads the remaining pictures", timeout=30)
        check(tiles() == DAY_A + DAY_B, f"all {DAY_A + DAY_B} pictures are loaded after scrolling")

        # Day A continued? No -- page 2 opens day B, so its section was appended
        # out of band, and page 3 continues day B in the same grid.
        groups = wd.script("return document.querySelectorAll('#timeline .timeline-group').length")
        check(groups == 2, f"one section per day (got {groups})")
        check(header_counts() == [str(DAY_A), str(DAY_B)],
              f"one header per day with its true count (got {header_counts()})")
        check(not wd.script("return !!document.querySelector('#timeline .timeline-sentinel')"),
              "sentinel disappears once the timeline is exhausted")

        print("ALL INFINITE SCROLL CHECKS PASSED")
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
