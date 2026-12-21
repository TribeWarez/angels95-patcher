#!/usr/bin/env python3
"""End-to-end test for the Angels95 Patcher CLI against a local HTTP server.

Covers:
  * website manifest parsing + relative asset URLs + forum/manifest news + JSON output
  * download -> SHA-256 verify -> zip extract -> overlay preserving user files
    and pruning stale .oz* packages while keeping imported_*
  * GitHub Releases API fallback (manifest 404), including asset digest verification
  * SHA-256 mismatch rejection (nothing applied, marker unchanged)
"""

import argparse
import hashlib
import http.server
import io
import json
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import zipfile
from pathlib import Path


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def bundle_entries(version: str, marker: str) -> dict:
    return {
        "System/Angels95.exe": f"MZ {marker} game {version}\n".encode(),
        "System/Angels95": f"MZ {marker} game {version}\n".encode(),
        "System/Angels95.ini": b"template-ini\n",
        "System/OzServer.ini": b"template-server-ini\n",
        "System/BUILD_VERSION": f"{version}\n".encode(),
        f"System/Data/new_{version}.ozpak": f"new-package-{version}\n".encode(),
        "System/Data/shared.ozpak": b"shared-package\n",
    }


def build_bundle(path: Path, version: str, marker: str) -> bytes:
    entries = bundle_entries(version, marker)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in entries.items():
            z.writestr(name, data)
    return path.read_bytes()


def build_tar_gz(path: Path, version: str, marker: str) -> bytes:
    entries = bundle_entries(version, marker)
    with tarfile.open(path, "w:gz") as tf:
        for name, data in entries.items():
            info = tarfile.TarInfo(name)
            info.size = len(data)
            info.mtime = 1700000000
            info.mode = 0o755 if name in ("System/Angels95", "System/Angels95.exe") else 0o644
            tf.addfile(info, io.BytesIO(data))
    return path.read_bytes()


class Handler(http.server.BaseHTTPRequestHandler):
    routes = {}

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        route = self.routes.get(path)
        if route is None:
            self.send_response(404)
            self.send_header("Content-Type", "text/plain")
            self.end_headers()
            self.wfile.write(b"not found")
            return
        data, ctype = route
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, fmt, *args):
        pass


def run_patcher(patcher: str, args: list, expect_rc: int = 0):
    cmd = [patcher, "--cli"] + args
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120)
    if proc.returncode != expect_rc:
        sys.stderr.write(f"command failed: {cmd}\nrc={proc.returncode} (expected {expect_rc})\n")
        sys.stderr.write("--- stdout ---\n" + proc.stdout + "\n")
        sys.stderr.write("--- stderr ---\n" + proc.stderr + "\n")
        raise AssertionError(f"unexpected exit code {proc.returncode} for {cmd}")
    return proc


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--patcher", required=True)
    ns = ap.parse_args()
    patcher = str(Path(ns.patcher).resolve())
    if not Path(patcher).exists():
        raise AssertionError(f"patcher binary not found: {patcher}")

    tmp = Path(tempfile.mkdtemp(prefix="angels95_patcher_it_"))
    try:
        files_dir = tmp / "files"
        files_dir.mkdir()

        zip_999 = files_dir / "System-b999.zip"
        data_999 = build_bundle(zip_999, "b999", "manifest")
        sha_999 = sha256_hex(data_999)

        tgz_999 = files_dir / "System-b999-linux-x86_64.tar.gz"
        data_tgz_999 = build_tar_gz(tgz_999, "b999", "manifest")
        sha_tgz_999 = sha256_hex(data_tgz_999)

        zip_1000 = files_dir / "System-b1000.zip"
        data_1000 = build_bundle(zip_1000, "b1000", "github")
        sha_1000 = sha256_hex(data_1000)

        tgz_1000 = files_dir / "System-b1000-linux-x86_64.tar.gz"
        data_tgz_1000 = build_tar_gz(tgz_1000, "b1000", "github")
        sha_tgz_1000 = sha256_hex(data_tgz_1000)

        zip_bad = files_dir / "System-b1001.zip"
        data_bad = build_bundle(zip_bad, "b1001", "bad")
        wrong_sha = "0" * 64

        manifest_999 = {
            "version": "b999",
            "name": "Angels95 b999",
            "published_at": "2026-12-21T12:00:00Z",
            "notes": "## Test release\n- **new** thing\n- [site](https://example.com)",
            "assets": {
                "windows-x86_64": {
                    "url": "/files/System-b999.zip",
                    "sha256": sha_999,
                    "size": len(data_999),
                },
                "linux-x86_64": {
                    "url": "/files/System-b999-linux-x86_64.tar.gz",
                    "sha256": sha_tgz_999,
                    "size": len(data_tgz_999),
                },
            },
            "news": [
                {"title": "Manifest news", "url": "/forum/manifest-news", "date": "2026-12-20", "author": "oz", "tag": "game"}
            ],
        }
        manifest_bad = {
            "version": "b1001",
            "notes": "bad checksum",
            "assets": {
                "windows-x86_64": {"url": "/files/System-b1001.zip", "sha256": wrong_sha, "size": len(data_bad)},
                "linux-x86_64": {"url": "/files/System-b1001.zip", "sha256": wrong_sha, "size": len(data_bad)},
            },
        }
        github_releases = [
            {
                "tag_name": "b1000",
                "name": "Angels95 Build b1000",
                "published_at": "2026-12-22T00:00:00Z",
                "body": "## GitHub release notes\n- **fallback** works",
                "html_url": "https://example.com/releases/b1000",
                "assets": [
                    {
                        "name": "System-b1000.zip",
                        "size": len(data_1000),
                        "browser_download_url": "PLACEHOLDER_1000_ZIP",
                        "digest": "sha256:" + sha_1000,
                    },
                    {
                        "name": "System-b1000-linux-x86_64.tar.gz",
                        "size": len(data_tgz_1000),
                        "browser_download_url": "PLACEHOLDER_1000_TGZ",
                        "digest": "sha256:" + sha_tgz_1000,
                    },
                ],
            }
        ]
        forum = {
            "threads": [
                {
                    "id": 1,
                    "slug": "welcome",
                    "tag": "new",
                    "sticky": False,
                    "title": "Forum thread",
                    "author": "tester",
                    "createdAt": "2026-12-19 10:00",
                    "replyCount": 2,
                }
            ]
        }

        Handler.routes = {
            "/files/System-b999.zip": (data_999, "application/zip"),
            "/files/System-b999-linux-x86_64.tar.gz": (data_tgz_999, "application/gzip"),
            "/files/System-b1000.zip": (data_1000, "application/zip"),
            "/files/System-b1000-linux-x86_64.tar.gz": (data_tgz_1000, "application/gzip"),
            "/files/System-b1001.zip": (data_bad, "application/zip"),
            "/patcher/manifest.json": (json.dumps(manifest_999).encode(), "application/json"),
            "/patcher/manifest_bad.json": (json.dumps(manifest_bad).encode(), "application/json"),
            "/api/threads": (json.dumps(forum).encode(), "application/json"),
        }
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        port = server.server_address[1]
        base = f"http://127.0.0.1:{port}"
        # GitHub fallback JSON needs the live base URL in the asset URLs.
        Handler.routes["/repos/TribeWarez/Angels-95/releases"] = (
            json.dumps(github_releases).replace("PLACEHOLDER_1000_ZIP", base + "/files/System-b1000.zip").replace(
                "PLACEHOLDER_1000_TGZ", base + "/files/System-b1000-linux-x86_64.tar.gz"
            ).encode(),
            "application/json",
        )
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()

        try:
            # --- Scenario A: website manifest + forum news + update + preserve/prune ---
            root = tmp / "installA"
            (root / "System" / "Data").mkdir(parents=True)
            (root / "GameData" / "Saves").mkdir(parents=True)
            (root / "System" / "Angels95.ini").write_text("user-settings\n", encoding="utf-8")
            (root / "System" / "Angels95.exe").write_text("old-exe\n", encoding="utf-8")
            (root / "System" / "BUILD_VERSION").write_text("b100\n", encoding="utf-8")
            (root / "System" / "Data" / "old.ozpak").write_text("old\n", encoding="utf-8")
            (root / "System" / "Data" / "old.oztex").write_text("oldtex\n", encoding="utf-8")
            (root / "System" / "Data" / "imported_custom.ozpak").write_text("custom\n", encoding="utf-8")
            (root / "GameData" / "Saves" / "slot1.sav").write_text("save\n", encoding="utf-8")

            common_a = [
                "--dir", str(root),
                "--manifest", base + "/patcher/manifest.json",
                "--github-api", base + "/no-github",
                "--forum-api", base + "/api/threads",
            ]
            p = run_patcher(patcher, ["--check", "--json"] + common_a)
            info = json.loads(p.stdout)
            check(info["installed"] == "b100", f"installed mismatch: {info}")
            check(info["latest"] == "b999", f"latest mismatch: {info}")
            check(info["updateAvailable"] is True, "expected update available")
            check(info["source"] == "website manifest", f"source mismatch: {info['source']}")
            check("Test release" in info["notes"], "manifest notes missing")
            check(info["releases"][0]["version"] == "b999", "latest not first in releases")
            titles = [n["title"] for n in info["news"]]
            check("Manifest news" in titles and "Forum thread" in titles, f"news mismatch: {titles}")

            p = run_patcher(patcher, ["--update"] + common_a)
            check("Updated to b999" in p.stdout, f"update output missing: {p.stdout}")
            check((root / "System" / "BUILD_VERSION").read_text(encoding="utf-8").strip() == "b999",
                  "BUILD_VERSION not updated")
            check((root / "System" / "Angels95.ini").read_text(encoding="utf-8") == "user-settings\n",
                  "user ini overwritten")
            check((root / "System" / "Data" / "new_b999.ozpak").exists(), "new package missing")
            check(not (root / "System" / "Data" / "old.ozpak").exists(), "stale old.ozpak not pruned")
            check(not (root / "System" / "Data" / "old.oztex").exists(), "stale old.oztex not pruned")
            check((root / "System" / "Data" / "imported_custom.ozpak").exists(), "imported ozpak pruned")
            check((root / "GameData" / "Saves" / "slot1.sav").read_text(encoding="utf-8") == "save\n",
                  "save modified")
            check("manifest game b999" in (root / "System" / "Angels95.exe").read_text(encoding="utf-8"),
                  "game exe not updated")

            p = run_patcher(patcher, ["--check", "--json"] + common_a)
            info = json.loads(p.stdout)
            check(info["installed"] == "b999", f"installed after update: {info}")
            check(info["updateAvailable"] is False, "expected up to date after update")

            # --- Scenario B: GitHub Releases fallback (manifest 404), digest verify ---
            root2 = tmp / "installB"
            common_b = [
                "--dir", str(root2),
                "--manifest", base + "/missing/manifest.json",
                "--github-api", base + "/repos/TribeWarez/Angels-95",
                "--forum-api", base + "/api/threads",
            ]
            p = run_patcher(patcher, ["--update"] + common_b)
            check("Updated to b1000" in p.stdout, f"github update output missing: {p.stdout}")
            check((root2 / "System" / "BUILD_VERSION").read_text(encoding="utf-8").strip() == "b1000",
                  "github BUILD_VERSION not written")
            check((root2 / "System" / "Data" / "new_b1000.ozpak").exists(), "github package missing")
            check((root2 / "System" / "Angels95.ini").read_text(encoding="utf-8") == "template-ini\n",
                  "fresh install template ini missing")
            p = run_patcher(patcher, ["--check", "--json"] + common_b)
            info = json.loads(p.stdout)
            check(info["source"] == "GitHub releases", f"github source mismatch: {info['source']}")
            check("GitHub release notes" in info["notes"], "github notes missing")
            titles = [n["title"] for n in info["news"]]
            check("Forum thread" in titles, f"github news missing: {titles}")

            # --- Scenario C: SHA-256 mismatch must fail without applying ---
            root3 = tmp / "installC"
            (root3 / "System").mkdir(parents=True)
            (root3 / "System" / "Angels95.exe").write_text("old-b100-exe\n", encoding="utf-8")
            (root3 / "System" / "BUILD_VERSION").write_text("b100\n", encoding="utf-8")
            p = run_patcher(patcher, [
                "--update",
                "--dir", str(root3),
                "--manifest", base + "/patcher/manifest_bad.json",
                "--github-api", base + "/no-github",
                "--forum-api", base + "/api/threads",
            ], expect_rc=1)
            check("SHA-256 mismatch" in p.stderr, f"expected sha mismatch error, got: {p.stderr}")
            check((root3 / "System" / "BUILD_VERSION").read_text(encoding="utf-8").strip() == "b100",
                  "marker changed after failed verification")
            check((root3 / "System" / "Angels95.exe").read_text(encoding="utf-8") == "old-b100-exe\n",
                  "exe changed after failed verification")
            check(not any(p.name.startswith(".patcher-") for p in root3.iterdir()),
                  "temporary directory left behind after failure")

            print("PASS integration_test")
        finally:
            server.shutdown()
            server.server_close()
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
