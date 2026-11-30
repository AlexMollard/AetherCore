import importlib.util
from pathlib import Path
import tempfile
import unittest
import sys

sys.dont_write_bytecode = True

module_path = Path(__file__).resolve().parents[2] / "tools" / "host_world.py"
spec = importlib.util.spec_from_file_location("host_world", module_path)
host = importlib.util.module_from_spec(spec)
spec.loader.exec_module(host)


class HostingBoundaries(unittest.TestCase):
    def test_private_directories_cannot_be_served(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            web = root / "web"
            web.mkdir()
            with self.assertRaises(ValueError):
                host.validate_private_paths(web, [web / "credentials"])
            with self.assertRaises(ValueError):
                host.validate_private_paths(web, [root])
            host.validate_private_paths(web, [root / "private"])

    def test_process_birth_identity_distinguishes_unowned_process(self):
        import os
        current = host.process_identity(os.getpid())
        self.assertTrue(current)
        self.assertFalse(host.matches_process({"pid": os.getpid(), "birth": "forged"}))
        self.assertTrue(host.matches_process({"pid": os.getpid(), "birth": current}))

    def test_wasm_mime_is_explicit(self):
        self.assertEqual(host.StaticHandler.extensions_map[".wasm"], "application/wasm")

    def test_module_mime_over_http(self):
        import functools
        import threading
        import urllib.request
        with tempfile.TemporaryDirectory() as temporary:
            (Path(temporary) / "runtime.mjs").write_text("export const ready = true;", encoding="utf-8")
            handler = functools.partial(host.StaticHandler, directory=temporary)
            server = host.http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{server.server_address[1]}/runtime.mjs") as response:
                    self.assertEqual(response.headers["Content-Type"], "text/javascript")
                    self.assertEqual(response.read(), b"export const ready = true;")
            finally:
                server.shutdown()
                server.server_close()
                thread.join()

    def test_runtime_gateway_configuration_preserves_export(self):
        import json
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "project.js"
            original = 'globalThis.aetherProject={"schemaVersion":1,"name":"Willowmere","network":{"gatewayUrl":"ws://127.0.0.1:8788/net","authToken":"old","targetAlias":"old"}};\n'
            path.write_text(original, encoding="utf-8")
            served = host.runtime_project_source(path.parent, "ws://192.168.1.8:8790/net", "test-token", 27056)
            value = json.loads(served.decode().removeprefix("globalThis.aetherProject=").strip().removesuffix(";"))
            self.assertEqual(value["network"], {"gatewayUrl": "ws://192.168.1.8:8790/net", "authToken": "test-token", "targetAlias": "willowmere", "serverPort": 27056})
            self.assertEqual(path.read_text(encoding="utf-8"), original)

    def test_tls_public_urls_are_a_strict_pair(self):
        for web, gateway in (
            ("https://village.example", ""),
            ("", "wss://village.example/net"),
            ("http://village.example", "wss://village.example/net"),
            ("https://village.example", "ws://village.example/net"),
            ("https://village.example/path", "wss://village.example/net"),
            ("https://user:secret@village.example", "wss://village.example/net"),
            ("https://village.example", "wss://village.example/other"),
            ("https://village.example", "wss://village.example/net?token=x"),
            ("https://village.example:99999", "wss://village.example/net"),
        ):
            with self.subTest(web=web, gateway=gateway):
                with self.assertRaises(ValueError):
                    host.public_urls(web, gateway, allow_lan=True)
        with self.assertRaises(ValueError):
            host.public_urls("https://village.example", "wss://village.example/net", allow_lan=False)
        self.assertEqual(host.public_urls("https://Village.example:443/", "wss://gateway.example:9443/net", allow_lan=True),
                         ("https://village.example/", "wss://gateway.example:9443/net", "https://village.example"))
        self.assertEqual(host.public_urls("", "", allow_lan=False), None)


if __name__ == "__main__":
    unittest.main()
