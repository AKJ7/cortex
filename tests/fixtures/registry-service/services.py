#!/usr/bin/env python3
"""The services `cx-registry` talks to, for tests/e2e.sh: an S3 object store and GitHub.

Usage: services.py <DIR>. Prints `port N`. Objects are files below <DIR>/<bucket>/. Every request to a
bucket must be signed (AWS Signature Version 4) with the key `test-key` and the secret `test-secret`.
GitHub has one account, `Ann-B`, which administers the organization `Acme`.
"""

import hashlib
import hmac
import http.server
import json
import os
import re
import sys
import urllib.parse
from xml.sax.saxutils import escape

ROOT = os.path.realpath(sys.argv[1])
PAGE = 3  # objects per list, so that lists have several pages


def signature(secret, request, body):
    """What the signature of a request must be, from what its Authorization header says was signed."""
    given = re.fullmatch(
        r"AWS4-HMAC-SHA256 Credential=([^/]+)/(\d{8}/[^/]+/s3/aws4_request), ?SignedHeaders=([^,]+), ?Signature=(\w+)",
        request.headers.get("Authorization", ""),
    )
    if not given or given[1] != "test-key":
        return None, None
    path, _, query = request.path.partition("?")
    headers = "".join(
        f"{name}:{' '.join(request.headers.get(name, '').split())}\n" for name in given[3].split(";")
    )
    payload = request.headers.get("x-amz-content-sha256", "")
    if payload not in ("UNSIGNED-PAYLOAD", hashlib.sha256(body).hexdigest()):
        return None, None
    canonical = "\n".join([request.command, path, query, headers, given[3], payload])
    scope = given[2]
    text = "\n".join(
        ["AWS4-HMAC-SHA256", request.headers["x-amz-date"], scope, hashlib.sha256(canonical.encode()).hexdigest()]
    )
    key = ("AWS4" + secret).encode()
    for part in scope.split("/"):
        key = hmac.new(key, part.encode(), hashlib.sha256).digest()
    return given[4], hmac.new(key, text.encode(), hashlib.sha256).hexdigest()


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def answer(self, status, body=b"", kind="application/xml", headers=()):
        body = body if isinstance(body, bytes) else body.encode()
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        for name, value in headers:
            self.send_header(name, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def handle_any(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        url = urllib.parse.urlsplit(self.path)
        query = dict(urllib.parse.parse_qsl(url.query))
        if url.path.startswith(("/login/", "/user")):
            return self.github(url.path, query, dict(urllib.parse.parse_qsl(body.decode())))
        given, wanted = signature("test-secret", self, body)
        if given is None or given != wanted:
            return self.answer(403, "<Error><Code>SignatureDoesNotMatch</Code><Message>bad signature</Message></Error>")
        bucket, _, key = urllib.parse.unquote(url.path).lstrip("/").partition("/")
        if not key:
            return self.list_objects(os.path.join(ROOT, bucket), query)
        file = os.path.join(ROOT, bucket, key)
        if self.command == "PUT":
            os.makedirs(os.path.dirname(file), exist_ok=True)
            with open(file, "wb") as out:
                out.write(body)
            return self.answer(200)
        if not os.path.isfile(file):
            return self.answer(404, "<Error><Code>NoSuchKey</Code></Error>")
        with open(file, "rb") as data:
            return self.answer(200, data.read(), "application/octet-stream")

    def list_objects(self, bucket, query):
        keys = sorted(
            os.path.relpath(os.path.join(at, name), bucket).replace(os.sep, "/")
            for at, _, names in os.walk(bucket)
            for name in names
        )
        keys = [key for key in keys if key.startswith(query.get("prefix", ""))]
        start = int(query.get("continuation-token", "page 0").split()[1])
        more = start + PAGE < len(keys)
        out = "<ListBucketResult>" + f"<IsTruncated>{str(more).lower()}</IsTruncated>"
        if more:
            out += f"<NextContinuationToken>page {start + PAGE}</NextContinuationToken>"
        out += "".join(f"<Contents><Key>{escape(key)}</Key></Contents>" for key in keys[start : start + PAGE])
        self.answer(200, out + "</ListBucketResult>")

    def github(self, path, query, form):
        if path == "/login/oauth/authorize":
            back = query["redirect_uri"] + "?" + urllib.parse.urlencode({"code": "c0de", "state": query["state"]})
            return self.answer(302, headers=[("Location", back)])
        if path == "/login/oauth/access_token":
            good = form.get("code") == "c0de" and form.get("client_secret") == "app-secret"
            return self.answer(200, "access_token=gho_test" if good else "error=bad_verification_code")
        if self.headers.get("Authorization") != "Bearer gho_test":
            return self.answer(401, "{}")
        if path == "/user":
            return self.answer(200, json.dumps({"id": 7, "login": "Ann-B", "created_at": "2020-01-01T00:00:00Z"}))
        return self.answer(
            200, json.dumps([{"role": "admin", "state": "active", "organization": {"login": "Acme"}}])
        )

    do_GET = do_HEAD = do_PUT = do_POST = handle_any


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
print(f"port {server.server_port}", flush=True)
server.serve_forever()
