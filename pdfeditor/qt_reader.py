"""Qt Quick development entry point. Keep Python bindings out of both processes."""
import argparse
import importlib.util
import io
import json
import math
import os
import sys
from pathlib import Path
import secrets
import subprocess
from http.server import BaseHTTPRequestHandler
from socketserver import TCPServer
from urllib.parse import urlparse
from urllib.request import url2pathname

from .meta import APP_VERSION


class Reader:
    def __init__(self):
        self.document = None
        self.revision = 0

    def open(self, path):
        from .core import Document
        path = Path(path)
        if (str(path).startswith(("\\\\", "//")) or path.suffix.lower() != ".pdf"
                or not path.is_absolute() or not path.is_file()):
            raise ValueError("로컬 PDF 파일을 선택하세요.")
        new = Document(str(path), isolated=True, read_only=True)
        if not new.page_count:
            new.close()
            raise ValueError("빈 문서입니다.")
        self.close()
        self.document = new
        self.revision += 1
        return dict(name=path.name, pages=new.page_count, revision=self.revision)

    def close(self):
        if self.document:
            self.document.close()
            self.document = None

    def image(self, revision, page, width):
        from PIL import Image
        doc = self.document
        if (not doc or revision != self.revision or not 0 <= page < doc.page_count
                or not 1 <= width <= 8192):
            raise ValueError("잘못된 페이지 요청입니다.")
        w, h = doc.page_size(page)
        if not (w > 0 and h > 0 and math.isfinite(w * h)):
            raise ValueError("페이지 크기를 확인하세요.")
        scale = min(width / w, 8192 / max(w, h), math.sqrt(10_000_000 / (w * h)))
        x, y, stride, data = doc.render(page, scale)
        with Image.frombytes("RGB", (x, y), data, "raw", "RGB", stride) as image:
            result = io.BytesIO()
            image.save(result, format="PNG", compress_level=1)
            return result.getvalue()


class Request(BaseHTTPRequestHandler):
    # Single-threaded service. Only this process owns the MuPDF document.
    timeout = 5

    def log_message(self, *args):
        pass

    def reply(self, body, mime="application/json", code=200):
        self.send_response(code)
        self.send_header("Content-Type", mime)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def handle_request(self):
        server = self.server
        if (self.headers.get("Host") != server.host or not self.path.startswith(server.prefix)
                or self.headers.get("Origin") not in (None, "null", "file://")):
            return self.reply(b"{}", code=403)
        route = self.path[len(server.prefix):]
        try:
            if self.command == "POST" and route == "open":
                size = int(self.headers.get("Content-Length", 0))
                if not 0 < size <= 65536:
                    raise ValueError()
                value = json.loads(self.rfile.read(size))
                if value == "":
                    return self.reply(json.dumps(server.initial).encode())
                url = urlparse(value)
                if url.scheme != "file" or url.netloc:
                    raise ValueError()
                info = server.reader.open(url2pathname(url.path))
                return self.reply(json.dumps(info).encode())
            if self.command == "POST" and route == "verified" and server.testing:
                server.verified = True
                return self.reply(b"{}")
            if self.command == "GET" and route.startswith("page/"):
                _, rev, page, width = route.split("/")
                return self.reply(server.reader.image(int(rev), int(page), int(width)), "image/png")
        except (ConnectionError, TimeoutError):
            return
        except Exception:
            return self.reply(b"{}", code=400)
        self.reply(b"{}", code=404)

    do_POST = do_GET = handle_request


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--qt", action="store_true")
    parser.add_argument("path", nargs="?")
    parser.add_argument("--qt-smoke", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    spec = importlib.util.find_spec("qt5_applications")
    if not spec:
        raise RuntimeError("Qt Quick runtime (qt5-applications) is required")
    runtime = Path(spec.origin).parent / "Qt" / "bin" / "qml.exe"
    qml = Path(__file__).with_name("qt") / "Reader.qml"
    reader = Reader()
    with TCPServer(("127.0.0.1", 0), Request) as server:
        server.testing = args.qt_smoke
        server.verified = False
        server.reader = reader
        server.host = f"127.0.0.1:{server.server_address[1]}"
        server.prefix = "/" + secrets.token_hex(32) + "/"
        server.initial = {}
        server.timeout = .2
        try:
            if args.path:
                server.initial = reader.open(Path(args.path).resolve())
            env = os.environ.copy()
            for key in ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH", "QML2_IMPORT_PATH"):
                env.pop(key, None)
            env["NO_PROXY"] = "127.0.0.1,localhost"
            command = [str(runtime), "-a", "widget", str(qml), "--",
                       "http://" + server.host + server.prefix, APP_VERSION,
                       "smoke" if args.qt_smoke else "reader"]
            with subprocess.Popen(command, env=env) as ui:
                while ui.poll() is None:
                    server.handle_request()
                if args.qt_smoke:
                    if not server.verified or any(mod.startswith(("PyQt", "PySide")) for mod in sys.modules):
                        return 2
                    print("Qt Quick verified without Python Qt bindings")
                return ui.returncode
        finally:
            reader.close()


if __name__ == "__main__":
    raise SystemExit(main())
