"""建 simimgui-v1.0 的 GitHub release，上传 bin/src 两个 zip。

照 nuttx-build/make_release_gh.py 的写法（三个坑都一样）：
- release body 从文件读，不要在 Python 里拼多行字符串
- `releases/tags/<tag>` 在 tag 挪过之后会 404，改成列出来自己比
- 替换资产必须先 DELETE 再 POST，同名上传会被拒
"""
import json
import os
import subprocess
import urllib.request

REPO = "denjhang/spfm_sid6581"
TAG = "simimgui-v1.0"
NAME = "SID 屏幕模拟器 v1.0：两个音频核心、真立体声、多芯片 4~10 SID"

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NOTES = os.path.join(ROOT, "nuttx-build", "tmp", "relnotes-v1.0.md")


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
    rels = api(hdr, f"https://api.github.com/repos/{REPO}/releases?per_page=40")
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
            "target_commitish": "main",
        }).encode()
        rel = api(hdr, f"https://api.github.com/repos/{REPO}/releases",
                  data=payload, method="POST")
        print("created:", rel["html_url"])
    else:
        payload = json.dumps({"name": NAME, "body": body}).encode()
        rel = api(hdr, f"https://api.github.com/repos/{REPO}/releases/{rel['id']}",
                  data=payload, method="PATCH")
        print("updated:", rel["html_url"])

    names = (f"spfm_sid6581-{TAG}-bin.zip", f"spfm_sid6581-{TAG}-src.zip")

    existing = {a["name"]: a["id"] for a in rel.get("assets", [])}
    for fname in names:
        if fname in existing:
            api(hdr, f"https://api.github.com/repos/{REPO}/releases/assets/"
                     f"{existing[fname]}", method="DELETE")
            print("deleted old asset:", fname)

    upload_base = rel["upload_url"].split("{")[0]
    for fname in names:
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
