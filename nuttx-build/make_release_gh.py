"""建 nuttx-v1.14 的 GitHub release，上传 bin/src 两个 zip。

没有 gh CLI，token 从 git credential 取。

三个坑（都踩过）：
- release body 从文件读，不要在 Python 里拼多行字符串（反斜杠会出事）
- `releases/tags/<tag>` 在 tag 挪过之后会 404，改成列出来自己比
- 替换资产必须先 DELETE 再 POST，同名上传会被拒
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "nuttx-v1.14"
NAME = "NuttX on RP2350 v1.14：投屏 + 遥控上板（连续可用约 5 秒，功能已齐）"

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NOTES = os.path.join(ROOT, "nuttx-build", "tmp", "relnotes-v114.md")


def get_token():
    out = subprocess.run(
        ["git", "credential", "fill"],
        input=b"protocol=https\nhost=github.com\n\n",
        capture_output=True, check=True,
    ).stdout.decode()
    for line in out.splitlines():
        if line.startswith("password="):
            return line[len("password="):]
    raise SystemExit("no token in git credential")


def api(hdr, url, data=None, method="GET"):
    req = urllib.request.Request(url, data=data, headers=hdr, method=method)
    with urllib.request.urlopen(req) as r:
        return json.load(r)


def find_release(hdr):
    rels = api(hdr, f"https://api.github.com/repos/{REPO}/releases?per_page=30")
    for r in rels:
        if r["tag_name"] == TAG:
            return r
    return None


def main():
    tok = get_token()
    hdr = {
        "Authorization": f"Bearer {tok}",
        "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28",
    }

    body = open(NOTES, encoding="utf-8").read()

    rel = find_release(hdr)
    if rel is None:
        payload = json.dumps({
            "tag_name": TAG,
            "name": NAME,
            "body": body,
            "draft": False,
            "prerelease": False,
        }).encode()
        rel = api(hdr, f"https://api.github.com/repos/{REPO}/releases",
                  data=payload, method="POST")
        print("created:", rel["html_url"])
    else:
        payload = json.dumps({"name": NAME, "body": body}).encode()
        rel = api(hdr, f"https://api.github.com/repos/{REPO}/releases/{rel['id']}",
                  data=payload, method="PATCH")
        print("updated:", rel["html_url"])

    existing = {a["name"]: a["id"] for a in rel.get("assets", [])}
    for fname in (f"spfm_sid6581-{TAG}-bin.zip", f"spfm_sid6581-{TAG}-src.zip"):
        if fname in existing:
            api(hdr, f"https://api.github.com/repos/{REPO}/releases/assets/"
                     f"{existing[fname]}", method="DELETE")
            print("deleted old asset:", fname)

    upload_base = rel["upload_url"].split("{")[0]
    for fname in (f"spfm_sid6581-{TAG}-bin.zip", f"spfm_sid6581-{TAG}-src.zip"):
        path = os.path.join(ROOT, fname)
        size = os.path.getsize(path)
        h2 = dict(hdr)
        h2["Content-Type"] = "application/zip"
        h2["Content-Length"] = str(size)
        with open(path, "rb") as f:
            data = f.read()
        req = urllib.request.Request(
            f"{upload_base}?name={fname}", data=data, headers=h2, method="POST")
        with urllib.request.urlopen(req) as r:
            asset = json.load(r)
        print("asset:", asset["name"], asset["size"], "B")


if __name__ == "__main__":
    main()
