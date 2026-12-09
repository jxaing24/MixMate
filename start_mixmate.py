#!/usr/bin/env python3
"""Run the MixMate website locally with Python's standard library."""
import argparse
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import shutil
import subprocess
import sys
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parent
WEB = ROOT / "web"


def open_browser(url):
    if sys.platform == "darwin":
        for name in ("Google Chrome", "Microsoft Edge"):
            roots = (Path("/Applications"), Path.home() / "Applications")
            if any((root / (name + ".app")).is_dir() for root in roots):
                subprocess.Popen(["open", "-a", name, url])
                return
    elif os.name == "nt":
        for variable in ("PROGRAMFILES", "PROGRAMFILES(X86)", "LOCALAPPDATA"):
            root = os.environ.get(variable)
            if not root:
                continue
            for relative in ("Google/Chrome/Application/chrome.exe",
                             "Microsoft/Edge/Application/msedge.exe"):
                executable = Path(root) / relative
                if executable.is_file():
                    subprocess.Popen([str(executable), url])
                    return
    else:
        for name in ("google-chrome", "google-chrome-stable", "chromium",
                     "chromium-browser", "microsoft-edge"):
            executable = shutil.which(name)
            if executable:
                subprocess.Popen([executable, url])
                return
    print("Open the address above in desktop Chrome or Edge.", flush=True)


def same_app(url):
    # Read only loopback and ignore proxies configured for Internet traffic.
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    for filename in ("index.html", "app.js", "recipes.js"):
        try:
            with opener.open(url + filename, timeout=0.3) as response:
                if response.read() != (WEB / filename).read_bytes():
                    return False
        except (OSError, urllib.error.URLError):
            return False
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-browser", action="store_true",
                        help="Print the address without opening a browser.")
    args = parser.parse_args()
    if not (WEB / "index.html").is_file():
        raise SystemExit("Extract the entire ZIP first. Keep the web folder next to this launcher.")
    for port in range(8765, 8775):
        url = "http://127.0.0.1:%d/" % port
        if same_app(url):
            print("MixMate is already running at " + url, flush=True)
            if not args.no_browser:
                open_browser(url)
            return
    handler = partial(SimpleHTTPRequestHandler, directory=str(WEB))
    server = None
    for port in range(8765, 8775):
        try:
            server = ThreadingHTTPServer(("127.0.0.1", port), handler)
            break
        except OSError:
            continue
    if server is None:
        raise SystemExit("Ports 8765-8774 are busy. Close an old local server and try again.")
    url = "http://127.0.0.1:%d/" % port
    print("\nMixMate is running locally at " + url, flush=True)
    print("Close miniterm, connect your micro:bit in the browser, then zero the empty bowl.")
    print("Keep this terminal window open. Press Ctrl+C to stop the local website.\n", flush=True)
    try:
        if not args.no_browser:
            open_browser(url)
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nMixMate local server stopped.")
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
