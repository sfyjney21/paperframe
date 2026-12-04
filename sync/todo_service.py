"""Serve a private e-paper snapshot of one Microsoft To Do list."""
from __future__ import annotations

import argparse
import hashlib
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
from tempfile import NamedTemporaryFile
from threading import Lock
from time import monotonic
from urllib.error import HTTPError
from urllib.parse import quote, urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener
import zlib

AUTHORITY = "https://login.microsoftonline.com/common"
GRAPH = "https://graph.microsoft.com"
SCOPES = [GRAPH + "/Tasks.Read"]
POLL_SECONDS = 60


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


class Graph:
    def __init__(self, client_id, cache_path):
        import msal

        self.cache_path = cache_path
        self.cache = msal.SerializableTokenCache()
        if cache_path.exists():
            self.cache.deserialize(cache_path.read_text())
        self.app = msal.PublicClientApplication(client_id, authority=AUTHORITY, token_cache=self.cache)
        self.http = build_opener(NoRedirect())

    def save_cache(self):
        if self.cache.has_state_changed:
            with NamedTemporaryFile(mode="w", dir=self.cache_path.parent, delete=False) as temp:
                staged = Path(temp.name)
                try:
                    temp.write(self.cache.serialize())
                    temp.flush()
                    os.replace(staged, self.cache_path)
                finally:
                    staged.unlink(missing_ok=True)

    def authorize(self):
        flow = self.app.initiate_device_flow(scopes=SCOPES)
        if "user_code" not in flow:
            raise RuntimeError("Microsoft device login unavailable: " + str(flow.get("error")))
        print(flow["message"], flush=True)
        result = self.app.acquire_token_by_device_flow(flow)
        if "access_token" not in result:
            raise RuntimeError("Microsoft authorization failed: " + str(result.get("error")))
        self.save_cache()

    def rows(self, path):
        accounts = self.app.get_accounts()
        if len(accounts) != 1:
            raise RuntimeError("Authorize exactly one Microsoft account")
        result = self.app.acquire_token_silent_with_error(SCOPES, account=accounts[0]) or {}
        self.save_cache()
        if "access_token" not in result:
            raise RuntimeError("Microsoft authorization requires user action")
        url = GRAPH + path
        for _ in range(100):
            parts = urlsplit(url)
            if (parts.scheme, parts.netloc) != ("https", "graph.microsoft.com"):
                raise RuntimeError("Unexpected Microsoft pagination URL")
            with self.http.open(Request(url, headers={
                "Authorization": "Bearer " + result["access_token"],
                "User-Agent": "PaperFrame/1.0",
            }), timeout=10) as response:
                page = json.load(response)
            yield from page["value"]
            url = page.get("@odata.nextLink")
            if not url:
                return
        raise RuntimeError("Microsoft pagination limit reached")


class Snapshot:
    def __init__(self, read_frame):
        self.read_frame = read_frame
        self.lock = Lock()
        self.next_refresh = 0.0
        self.frame = None

    def load(self):
        with self.lock:
            if monotonic() >= self.next_refresh:
                self.next_refresh = monotonic() + POLL_SECONDS
                try:
                    data = self.read_frame()
                    if len(data) != 105984:
                        raise ValueError("Invalid frame size")
                    self.frame = (data, '"' + hashlib.sha256(data).hexdigest() + '"',
                                  f"{zlib.crc32(data):08x}")
                except HTTPError as error:
                    retry_after = error.headers.get("Retry-After", "")
                    if retry_after.isdecimal():
                        self.next_refresh = monotonic() + max(POLL_SECONDS, int(retry_after))
                    print(f"Microsoft request failed (HTTP {error.code})", flush=True)
                except Exception as error:
                    print(f"Snapshot unavailable ({type(error).__name__})", flush=True)
            return self.frame


def handler_for(token, snapshot):
    class Handler(BaseHTTPRequestHandler):
        timeout = 10

        def log_message(self, *_):
            pass

        def respond(self, status, length=0):
            self.send_response(status)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(length))

        def do_GET(self):
            if self.path != "/frame":
                self.respond(404)
            elif not hmac.compare_digest(self.headers.get("Authorization", "").encode(), token):
                self.respond(401)
            else:
                frame = snapshot.load()
                if frame is None:
                    self.respond(503)
                    self.send_header("Retry-After", str(POLL_SECONDS))
                else:
                    data, etag, crc = frame
                    unchanged = self.headers.get("If-None-Match") == etag
                    self.respond(304 if unchanged else 200, len(data))
                    self.send_header("ETag", etag)
                    if not unchanged:
                        self.send_header("Content-Type", "application/octet-stream")
                        self.send_header("X-PaperFrame-CRC32", crc)
                    self.end_headers()
                    if not unchanged:
                        self.wfile.write(data)
                    return
            self.end_headers()

    return Handler


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["authorize", "lists", "serve"])
    parser.add_argument("--config", type=Path, required=True)
    args = parser.parse_args()
    os.umask(0o077)
    stat = args.config.stat()
    credentials = os.environ.get("CREDENTIALS_DIRECTORY")
    systemd_credential = (
        credentials and args.config.parent == Path(credentials)
        and Path(credentials).stat().st_uid == stat.st_uid == 0
        and not (Path(credentials).stat().st_mode & 0o027)
        and not (stat.st_mode & 0o027)
    )
    if stat.st_mode & 0o077 and not systemd_credential:
        parser.error("Config file must be private (chmod 600)")
    config = json.loads(args.config.read_text())
    fixture_frame = config.get("fixture_frame")
    if fixture_frame and args.action != "serve":
        parser.error("The fixture supports serve only")
    if not fixture_frame:
        graph = Graph(config["client_id"], Path(config["token_cache"]))
        if args.action == "authorize":
            graph.authorize()
            return
        if args.action == "lists":
            fields = ("id", "displayName", "wellknownListName")
            lists = [{key: entry.get(key) for key in fields}
                     for entry in graph.rows("/v1.0/me/todo/lists")]
            print(json.dumps(lists, ensure_ascii=False, indent=2))
            return
        from todo_card import pack, render

        list_path = "/v1.0/me/todo/lists/" + quote(config["list_id"], safe="")
        list_path += "/tasks"
        font_path = Path(config["font"])
        fields = ("title", "createdDateTime", "status", "importance", "dueDateTime")

        def read_frame():
            tasks = [{key: task.get(key) for key in fields} for task in graph.rows(list_path)]
            return pack(render(tasks, font_path))
    else:
        read_frame = Path(fixture_frame).read_bytes

    secret = config["device_token"]
    if not isinstance(secret, str) or not re.fullmatch(r"[A-Za-z0-9_-]{32,96}", secret):
        parser.error("Expected a private URL-safe device token of 32 to 96 characters")
    handler = handler_for(b"Bearer " + secret.encode(), Snapshot(read_frame))
    with ThreadingHTTPServer(("127.0.0.1", int(config.get("port", 18085))), handler) as server:
        server.serve_forever()


if __name__ == "__main__":
    main()
