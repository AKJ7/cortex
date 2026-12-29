#!/usr/bin/env python3
"""A visitor of `cx-registry`'s website, for tests/e2e.sh.

Usage: sign_in.py <REGISTRY URL>. Signs in through (the fake) GitHub, claims the scope `acme`, makes a
token named `laptop`, and prints it.
"""

import http.cookiejar
import re
import sys
import urllib.parse
import urllib.request

url = sys.argv[1]
browser = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
page = browser.open(url + "/login").read().decode()
form = re.search(r'name="form" value="(\w+)"', page)[1]


def post(path, **fields):
    return browser.open(url + path, urllib.parse.urlencode({"form": form, **fields}).encode()).read().decode()


assert "Claim acme" in page, page
assert "Claim acme" not in post("/account/scopes", scope="acme")
print(re.search(r"<pre><code>([^<]+)", post("/account/tokens", name="laptop", publish="on"))[1])
