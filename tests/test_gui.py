#!/usr/bin/env python3
"""End-to-end GUI/HTMX interaction test for hyperpix.

Boots the real server binary, logs in, and drives the user interactions the way
HTMX does (HX-Request headers, fragment swaps, HX-Redirect, multipart upload).
Run by CTest as `hyperpix_gui_tests` with the hyperpix binary as argv[1].
"""

import http.cookiejar
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import zlib

BINARY = sys.argv[1] if len(sys.argv) > 1 else "build-agent/hyperpix"


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):  # noqa: D401 - never follow redirects
        return None


class Client:
    def __init__(self, base):
        self.base = base
        self.jar = http.cookiejar.CookieJar()
        self.opener = urllib.request.build_opener(
            urllib.request.HTTPCookieProcessor(self.jar), NoRedirect()
        )

    def request(self, method, path, data=None, headers=None):
        request = urllib.request.Request(self.base + path, data=data, method=method)
        for key, value in (headers or {}).items():
            request.add_header(key, value)
        try:
            response = self.opener.open(request, timeout=15)
            return response.status, response.headers, response.read()
        except urllib.error.HTTPError as error:
            return error.code, error.headers, error.read()


def make_png(width, height, seed):
    rows = bytearray()
    for y in range(height):
        rows.append(0)  # filter type
        for x in range(width):
            rows += bytes([(x * 9 + seed) % 256, (y * 7 + seed) % 256, (x + y + seed) % 256])
    def chunk(tag, payload):
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b"")


def multipart(filename, content, content_type="image/png"):
    boundary = "----hyperpixgui"
    body = bytearray()
    body += f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{filename}"\r\n'.encode()
    body += f"Content-Type: {content_type}\r\n\r\n".encode()
    body += content + b"\r\n"
    body += f"--{boundary}--\r\n".encode()
    return boundary, bytes(body)


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def check(condition, message):
    if not condition:
        raise AssertionError(message)
    print(f"  ok: {message}")


def wait_for_server(client, log_path):
    for _ in range(100):
        try:
            status, _, _ = client.request("GET", "/api/health")
            if status == 200:
                return
        except Exception:
            pass
        time.sleep(0.1)
    with open(log_path) as log:
        sys.stderr.write(log.read())
    raise AssertionError("server did not become ready")


def main():
    root = tempfile.mkdtemp(prefix="hyperpix_gui_")
    data = os.path.join(root, "data")
    collection = os.path.join(root, "collection")
    userdata = os.path.join(root, "userdata")
    os.makedirs(collection, exist_ok=True)
    os.makedirs(userdata, exist_ok=True)
    with open(os.path.join(collection, "existing.png"), "wb") as handle:
        handle.write(make_png(64, 48, 3))

    env = dict(os.environ)
    env.update(
        HYPERPIX_DATA_DIR=data,
        HYPERPIX_SEED_DEMO="0",
        HYPERPIX_RESCAN_INTERVAL="1",  # rescan the collection every second
    )
    db = os.path.join(data, "db")

    # create a collection user through the CLI
    created = subprocess.run(
        [BINARY, "user", "add", "--db", db, "--email", "gui@test.local",
         "--mediadir", collection, "--datadir", userdata],
        env=env, capture_output=True, text=True,
    )
    check(created.returncode == 0, f"user add CLI: {created.stderr.strip() or created.stdout.strip()}")

    # accounts start without a password: define one through the CLI
    passwd = subprocess.run(
        [BINARY, "user", "passwd", "--db", db, "--email", "gui@test.local", "--password", "secret123"],
        env=env, capture_output=True, text=True,
    )
    check(passwd.returncode == 0, f"user passwd CLI: {passwd.stderr.strip() or passwd.stdout.strip()}")

    port = free_port()
    env["HYPERPIX_BASE_URL"] = f"http://127.0.0.1:{port}"
    log_path = os.path.join(root, "server.log")
    log = open(log_path, "w")
    server = subprocess.Popen(
        [BINARY, "serve", "--db", db, "--listen", f"127.0.0.1:{port}"],
        env=env, stdout=log, stderr=subprocess.STDOUT,
    )
    try:
        base = f"http://127.0.0.1:{port}"
        anon = Client(base)
        wait_for_server(anon, log_path)
        print("server ready")

        # 1. login-first page + embedded assets
        status, _, body = anon.request("GET", "/")
        check(status == 200 and b'action="/auth/login"' in body, "root shows the login page")
        status, _, body = anon.request("GET", "/static/htmx.min.js")
        check(status == 200 and body.startswith(b"var htmx"), "htmx bundle is served")
        status, _, body = anon.request("GET", "/static/app.js")
        check(status == 200 and b"IntersectionObserver" not in body, "app.js has no hand-written infinite scroll")

        # 2. log in with the password defined through the CLI
        status, headers, _ = anon.request("POST", "/auth/login", b"email=gui%40test.local&password=secret123",
                                          {"Content-Type": "application/x-www-form-urlencoded"})
        check(status == 303 and headers.get("Location") == "/photos", "login signs in with the CLI-set password")

        # 3. existing collection is visible
        status, _, body = anon.request("GET", "/photos")
        check(status == 200 and body.count(b"asset-tile") == 1, "existing collection picture is in the timeline")
        status, _, assets_body = anon.request("GET", "/api/assets")
        assets = json.loads(assets_body)["data"]
        check(len(assets) == 1, "one asset in the library API")
        asset_id = assets[0]["id"]

        # 4. HTMX infinite-scroll fragment (no wrapper)
        status, _, body = anon.request("GET", "/photos/timeline", headers={"HX-Request": "true"})
        check(status == 200 and b'id="timeline"' not in body, "timeline endpoint returns a bare fragment")

        # 5. HTMX upload (multipart) lands in the collection and returns HX-Redirect
        boundary, payload = multipart("holiday.png", make_png(80, 60, 11))
        status, headers, _ = anon.request(
            "POST", "/api/assets", payload,
            {"Content-Type": f"multipart/form-data; boundary={boundary}", "HX-Request": "true"})
        check(status == 200 and headers.get("HX-Redirect") == "/photos", "HTMX upload returns HX-Redirect")
        check(len(os.listdir(collection)) == 2, "uploaded file is written into the collection folder")
        status, _, body = anon.request("GET", "/photos")
        check(body.count(b"asset-tile") == 2, "timeline shows the uploaded picture")

        # 6. HTMX favorite action -> HX-Redirect back to the viewer
        status, headers, _ = anon.request("POST", f"/assets/{asset_id}/favorite", b"back=viewer",
                                          {"Content-Type": "application/x-www-form-urlencoded", "HX-Request": "true"})
        check(status == 200 and headers.get("HX-Redirect") == f"/photos/{asset_id}", "HTMX favorite returns HX-Redirect")
        # plain post still uses a 3xx
        status, headers, _ = anon.request("POST", f"/assets/{asset_id}/archive", b"back=viewer",
                                          {"Content-Type": "application/x-www-form-urlencoded"})
        check(status == 303, "plain form post still returns 303")
        anon.request("POST", f"/assets/{asset_id}/unarchive", b"back=viewer",
                     {"Content-Type": "application/x-www-form-urlencoded"})

        # 7. modals are fetched into #modal-root
        status, _, body = anon.request("GET", "/albums/new", headers={"HX-Request": "true"})
        check(status == 200 and b'<div class="modal"' in body and b'hx-post="/albums"' in body, "create-album modal fragment")
        status, headers, _ = anon.request("POST", "/albums", b"name=GUI%20album",
                                          {"Content-Type": "application/x-www-form-urlencoded", "HX-Request": "true"})
        album_location = headers.get("HX-Redirect", "")
        check(status == 200 and album_location.startswith("/albums/"), "HTMX create album returns HX-Redirect")
        album_id = album_location.rsplit("/", 1)[-1]
        status, _, body = anon.request("GET", f"/albums/{album_id}/add", headers={"HX-Request": "true"})
        check(status == 200 and b'name="asset_id"' in body, "add-photos modal lists assets")
        status, headers, _ = anon.request("POST", f"/albums/{album_id}/add", f"asset_id={asset_id}".encode(),
                                          {"Content-Type": "application/x-www-form-urlencoded", "HX-Request": "true"})
        check(status == 200 and headers.get("HX-Redirect") == f"/albums/{album_id}", "HTMX add-to-album returns HX-Redirect")

        # 8. sharing via HTMX and public access without a session
        status, headers, _ = anon.request(
            "POST", "/sharing/links", f"target_type=album&target_id={album_id}".encode(),
            {"Content-Type": "application/x-www-form-urlencoded", "HX-Request": "true"})
        check(status == 200 and headers.get("HX-Redirect") == "/sharing/links", "HTMX share link creation")
        status, _, body = anon.request("GET", "/sharing/links")
        marker = body.find(b"/share/")
        check(status == 200 and marker != -1 and b"data-copy=" in body, "shared links list shows a copyable URL")
        key = body[marker + len(b"/share/"):marker + len(b"/share/") + 24].decode()
        # A fresh, cookie-less client stands in for an anonymous visitor.
        public = Client(base)
        status, _, body = public.request("GET", f"/share/{key}")
        check(status == 200 and b"shared" in body.lower(), "public share page is reachable without a session")
        status, headers, _ = public.request("GET", f"/api/share/{key}/thumbnail/{asset_id}")
        check(status == 200 and headers.get("Content-Type") == "image/webp",
              f"public shared thumbnail is served (key={key} asset={asset_id} status={status} ct={headers.get('Content-Type')})")

        # 9. non-shared media stays private
        status, _, _ = public.request("GET", f"/api/assets/{asset_id}/thumbnail")
        check(status == 401, "non-shared thumbnail requires a session")

        # 10. map + manual location editing
        status, headers, _ = anon.request(
            "POST", f"/assets/{asset_id}/location", b"lat=48.8566&lon=2.3522&city=Paris&country=France",
            {"Content-Type": "application/x-www-form-urlencoded", "HX-Request": "true"})
        check(status == 200 and headers.get("HX-Redirect") == f"/photos/{asset_id}", "HTMX set-location returns HX-Redirect")
        status, _, body = anon.request("GET", "/api/map/markers")
        check(status == 200 and asset_id.encode() in body and b"48.856600" in body, "markers API returns the located photo")
        status, _, body = anon.request("GET", "/map")
        check(status == 200 and b"/static/map.js" in body and b'id="map-data"' in body and asset_id.encode() in body,
              "map page ships map.js and marker data")
        status, _, body = anon.request("GET", f"/assets/{asset_id}/location", headers={"HX-Request": "true"})
        check(status == 200 and b"location-picker" in body, "location editor modal renders a Leaflet picker")

        # 11. security: response hardening and non-inline uploads
        status, headers, _ = anon.request("GET", "/photos")
        check(headers.get("X-Content-Type-Options") == "nosniff" and bool(headers.get("Content-Security-Policy")),
              "HTML responses set nosniff and a CSP")
        boundary, payload = multipart("evil.svg",
                                      b"<svg xmlns='http://www.w3.org/2000/svg'><script>alert(1)</script></svg>",
                                      "image/svg+xml")
        anon.request("POST", "/api/assets", payload,
                     {"Content-Type": f"multipart/form-data; boundary={boundary}", "HX-Request": "true"})
        status, _, assets_body = anon.request("GET", "/api/assets")
        svg = next((a for a in json.loads(assets_body)["data"] if a["originalFileName"] == "evil.svg"), None)
        check(svg is not None, "svg upload accepted")
        status, headers, _ = anon.request("GET", f"/api/assets/{svg['id']}/original")
        check(status == 200 and headers.get("Content-Type") == "application/octet-stream"
              and "attachment" in (headers.get("Content-Disposition") or ""),
              "non-inline upload is served as an octet-stream attachment")

        # share URLs must not be built from the Host header
        status, _, body = anon.request("GET", "/sharing/links", headers={"Host": "evil.example"})
        check(b"evil.example" not in body and f"127.0.0.1:{port}".encode() in body,
              "share URLs use the configured base URL, not the Host header")

        # 12. the periodic rescan indexes files dropped into the collection while
        # the server is running (no restart needed).
        with open(os.path.join(collection, "external.png"), "wb") as handle:
            handle.write(make_png(40, 30, 21))
        deadline = time.time() + 15
        found = False
        while time.time() < deadline:
            status, _, assets_body = anon.request("GET", "/api/assets")
            if any(a["originalFileName"] == "external.png" for a in json.loads(assets_body)["data"]):
                found = True
                break
            time.sleep(0.5)
        check(found, "periodic rescan indexes files added to the collection while running")

        print("ALL GUI INTERACTION CHECKS PASSED")
    finally:
        server.terminate()
        try:
            server.wait(timeout=10)
        except subprocess.TimeoutExpired:
            server.kill()
        log.close()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    main()
