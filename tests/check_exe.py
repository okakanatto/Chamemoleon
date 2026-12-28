#!/usr/bin/env python3
"""できたexeを読んで調べる。標準ライブラリだけで動き、Windowsでなくても使える

  python tests/check_exe.py Chamemoleon.exe
  python tests/check_exe.py Chamemoleon.exe --skip cfg cet --dll msvcrt.dll

不合格があれば1を返す。--skip は項目を外し、--dll は読み込んでよいDLLを足す。
"""
import argparse
import re
import struct
import sys
import xml.etree.ElementTree as ElementTree
from pathlib import Path

DESCRIPTION = "テキストエディター"
MAX_SIZE = 5 * 1024 * 1024
SYSTEM32_ONLY = 0x800  # LOAD_LIBRARY_SEARCH_SYSTEM32

# 読み込んでよいDLL。ここにないものが入ったら、要る理由を確かめてから足す
ALLOWED = {
    "advapi32.dll", "d2d1.dll", "dwmapi.dll", "dwrite.dll", "gdi32.dll", "imm32.dll", "kernel32.dll", "ole32.dll",
    "oleaut32.dll", "shell32.dll", "user32.dll",
}

# 通信用。名前を使って後から読み込むこともできるので、文字列としても探す
NETWORK = (
    "ws2_32", "wsock32", "mswsock", "winhttp", "wininet", "urlmon", "iphlpapi", "dnsapi", "webio", "httpapi",
    "rasapi32", "rasman", "netapi32", "wldap32",
)

ITEMS = {
    "x64": "64ビット（x64）",
    "size": "大きさ",
    "aslr": "ASLR（高エントロピー）",
    "nx": "NX",
    "cfg": "CFG",
    "cet": "CET",
    "loadflags": "DependentLoadFlags",
    "pdb": "PDBの記録",
    "manifest": "マニフェスト",
    "icon": "アイコン",
    "version": "バージョン情報",
    "dll": "読み込むDLL",
    "network": "通信用のDLL",
}

RT_ICON, RT_GROUP_ICON, RT_VERSION, RT_MANIFEST = 3, 14, 16, 24
IMPORT, RESOURCE, DEBUG, LOAD_CONFIG, DELAY_IMPORT = 1, 2, 6, 10, 13
CODEVIEW, EX_DLL_CHARACTERISTICS = 2, 20

# IMAGE_LOAD_CONFIG_DIRECTORY64 の中の位置
DEPENDENT_LOAD_FLAGS, GUARD_FUNCTION_COUNT, GUARD_FLAGS = 78, 136, 144


class Wrong(Exception):
    """不合格の理由"""


class Exe:
    """PE形式のうち、検査に要るところだけを読む"""

    def __init__(self, data):
        self.data = data
        if data[:2] != b"MZ":
            raise Wrong("exeではありません")
        self.header, = self.read("I", 0x3C)
        if data[self.header:self.header + 4] != b"PE\0\0":
            raise Wrong("exeではありません")
        self.machine, count, _, _, _, size, self.traits = self.read("HHIIIHH", self.header + 4)
        self.optional = self.header + 24
        if self.read("H", self.optional) != (0x20B,):
            raise Wrong("64ビットのexeではありません")
        self.flags, = self.read("H", self.optional + 70)
        self.sections = [self.read("IIII", self.optional + size + 40 * i + 8) for i in range(count)]

    def read(self, form, at):
        if at < 0:
            raise Wrong("途中で切れているか、壊れています")
        try:
            return struct.unpack_from("<" + form, self.data, at)
        except struct.error:
            raise Wrong("途中で切れているか、壊れています") from None

    def place(self, rva):
        """読み込んだ後の番地から、ファイルの中の位置を求める"""
        for _, start, size, offset in self.sections:
            if start <= rva < start + size:
                return rva - start + offset
        raise Wrong(f"番地 0x{rva:X} がファイルの中にありません")

    def text(self, rva):
        at = self.place(rva)
        end = self.data.find(b"\0", at)
        return self.data[at:end].decode("ascii", "replace")

    def directory(self, index):
        """(番地, 大きさ)。なければ (0, 0)"""
        count, = self.read("I", self.optional + 108)
        return self.read("II", self.optional + 112 + 8 * index) if index < count else (0, 0)

    def imports(self):
        return self.names(IMPORT, "IIIII", 3)

    def delay_imports(self):
        return self.names(DELAY_IMPORT, "IIIIIIII", 1)

    def names(self, index, form, column):
        found = []
        at = self.directory(index)[0]
        if at:
            at = self.place(at)
            while (row := self.read(form, at))[column]:
                found.append(self.text(row[column]))
                at += struct.calcsize(form)
        return found

    def load_config(self, offset, form):
        """(値, ファイルの中の位置)。exeに記録がないか、そこまで届かなければ (0, None)"""
        rva = self.directory(LOAD_CONFIG)[0]
        if not rva:
            return 0, None
        at = self.place(rva)
        if self.read("I", at)[0] < offset + struct.calcsize(form):
            return 0, None
        return self.read(form, at + offset)[0], at + offset

    def debug(self, kind):
        """種類の合うデバッグ情報の (位置, 大きさ)"""
        rva, size = self.directory(DEBUG)
        rows = [self.read("IIIIIII", self.place(rva) + 28 * i) for i in range(size // 28)]
        return [(offset, length) for _, _, _, found, length, _, offset in rows if found == kind]

    def resources(self, kind):
        """種類の合うリソースの {番号: [中身]}。言語ごとに分かれていれば、1つの番号に2つ以上入る"""
        rva = self.directory(RESOURCE)[0]
        if not rva:
            return {}
        top = self.place(rva)

        def entries(at):
            named, numbered = self.read("HH", at + 12)
            for i in range(named + numbered):
                name, child = self.read("II", at + 16 + 8 * i)
                yield name, top + (child & 0x7FFFFFFF)

        found = {}
        for _, folder in (entry for entry in entries(top) if entry[0] == kind):
            for name, languages in entries(folder):
                for _, leaf in entries(languages):
                    address, size = self.read("II", leaf)
                    at = self.place(address)
                    found.setdefault(name, []).append(self.data[at:at + size])
        return found


def check_x64(exe):
    if exe.machine != 0x8664:
        raise Wrong(f"別の種類のCPU用です（0x{exe.machine:04X}）")


def check_size(exe):
    size = f"{len(exe.data):,}バイト"
    if len(exe.data) > MAX_SIZE:
        raise Wrong(f"{size}。上限は{MAX_SIZE:,}バイト")
    return size


def check_aslr(exe):
    lacking = [name for bit, name in ((0x40, "DYNAMIC_BASE"), (0x20, "HIGH_ENTROPY_VA")) if not exe.flags & bit]
    if exe.traits & 1:
        lacking.append("再配置の情報")
    if lacking:
        raise Wrong("ないもの：" + "、".join(lacking))


def check_nx(exe):
    if not exe.flags & 0x100:
        raise Wrong("NX_COMPAT がありません")


def check_cfg(exe):
    if not exe.flags & 0x4000:
        raise Wrong("GUARD_CF がありません")
    flags, _ = exe.load_config(GUARD_FLAGS, "I")
    count, _ = exe.load_config(GUARD_FUNCTION_COUNT, "Q")
    if flags & 0x500 != 0x500 or not count:  # 検査つきでコンパイルされ、呼んでよい関数の表がある
        raise Wrong(f"関数の表がありません（GuardFlags 0x{flags:X}、{count}個）")
    return f"関数 {count}個"


def check_cet(exe):
    if not any(exe.read("I", at)[0] & 1 for at, _ in exe.debug(EX_DLL_CHARACTERISTICS)):
        raise Wrong("CET_COMPAT がありません")


def check_loadflags(exe):
    flags, at = exe.load_config(DEPENDENT_LOAD_FLAGS, "H")
    if at is None:
        raise Wrong("記録がありません")
    if flags != SYSTEM32_ONLY:
        raise Wrong(f"0x{flags:X}。0x{SYSTEM32_ONLY:X} にします")
    return f"0x{flags:X}"


def check_pdb(exe):
    names = []
    for at, size in exe.debug(CODEVIEW):
        if exe.data[at:at + 4] != b"RSDS":
            raise Wrong("読めない形です")
        names.append(exe.data[at + 24:at + size].split(b"\0")[0].decode("utf-8", "replace"))
    for name in names:
        if not re.fullmatch(r"[\w.-]+\.pdb", name, re.ASCII):
            raise Wrong(f"ファイル名だけになっていません：{name}")
    return "、".join(names) or "なし"


def check_manifest(exe):
    # 1番だけが、起動するときに使われる
    found = exe.resources(RT_MANIFEST).get(1)
    if not found:
        raise Wrong("入っていません")
    lacking = [name for text in found for name in lacking_in_manifest(text)]
    if lacking:
        raise Wrong("ないか、違うもの：" + "、".join(lacking))


def lacking_in_manifest(text):
    settings = "{http://schemas.microsoft.com/SMI/2016/WindowsSettings}"
    try:
        root = ElementTree.fromstring(text)
    except ElementTree.ParseError as error:
        return [f"XMLとして読めない（{error}）"]

    def value(tag):
        return (root.findtext(f".//{settings}{tag}") or "").strip().lower()

    def attributes(tag, *names):
        return [tuple(e.get(name, "") for name in names) for e in root.iter() if e.tag.rpartition("}")[2] == tag]

    parts = attributes("assemblyIdentity", "name", "version", "processorArchitecture", "publicKeyToken")
    checks = {
        "comctl32 v6": any(
            name == "Microsoft.Windows.Common-Controls" and version.startswith("6.")
            and cpu in ("*", "amd64") and key == "6595b64144ccf1df" for name, version, cpu, key in parts),
        "PerMonitorV2": value("dpiAwareness").split(",")[0].strip() == "permonitorv2",
        "longPathAware": value("longPathAware") == "true",
        "asInvoker": attributes("requestedExecutionLevel", "level", "uiAccess") in ([("asInvoker", "false")], [("asInvoker", "")]),
        "supportedOS（Windows 10、11）": ("{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}",) in [
            (name.lower(),) for name, in attributes("supportedOS", "Id")],
    }
    return [name for name, good in checks.items() if not good]


def check_icon(exe):
    groups, pictures = exe.resources(RT_GROUP_ICON), exe.resources(RT_ICON)
    if not groups:
        raise Wrong("入っていません")
    sizes = []
    for group in next(iter(groups.values())):
        count, = struct.unpack_from("<H", group, 4)
        for i in range(count):
            width, *_, number = struct.unpack_from("<BBBBHHIH", group, 6 + 14 * i)
            if number not in pictures:
                raise Wrong(f"{width or 256}の絵がありません")
            sizes.append(width or 256)
    if not sizes:
        raise Wrong("絵が1つもありません")
    return "、".join(map(str, sorted(set(sizes))))


def check_version(exe):
    found = [dict(version_strings(data)) for block in exe.resources(RT_VERSION).values() for data in block]
    if not found:
        raise Wrong("入っていません")
    for strings in found:
        if strings.get("FileDescription") != DESCRIPTION:
            raise Wrong(f"説明が「{DESCRIPTION}」ではありません：{strings.get('FileDescription', '（なし）')}")
    return f"{found[0].get('ProductName', '')} {found[0].get('FileVersion', '')}、{DESCRIPTION}"


def version_strings(data, start=0, end=None):
    """入れ子をたどり、(名前, 値) を順に返す"""
    end = len(data) if end is None else end
    while start + 6 <= end:
        length, size, is_text = struct.unpack_from("<HHH", data, start)
        if length < 6:
            return
        stop = min(start + length, end)
        letters = data[start + 6:stop].decode("utf-16-le", "replace")
        name = letters.split("\0")[0]
        value = (start + 6 + 2 * len(name) + 2 + 3) & ~3
        if is_text and size:
            yield name, data[value:stop].decode("utf-16-le", "replace").split("\0")[0]
        else:
            yield from version_strings(data, (value + size + 3) & ~3, stop)
        start = (start + length + 3) & ~3


def check_dll(exe, more=()):
    allowed = ALLOWED | {name.lower() for name in more}
    strangers = [name for name in exe.imports() + exe.delay_imports() if name.lower() not in allowed]
    if strangers:
        raise Wrong("許していないもの：" + "、".join(strangers))


def check_network(exe):
    lowered = exe.data.lower()
    found = []
    for name in NETWORK:
        # 別の言葉の一部と取り違えないよう、前後が文字でないものだけを数える
        plain = re.escape(name.encode())
        wide = re.escape(name.encode("utf-16-le"))
        if re.search(rb"(?<![a-z0-9_])" + plain + rb"(?![a-z0-9_])", lowered):
            found.append(f"{name}（ASCII）")
        if re.search(rb"(?<![a-z0-9_]\0)" + wide + rb"(?![a-z0-9_]\0)", lowered):
            found.append(f"{name}（UTF-16）")
    if found:
        raise Wrong("名前が入っています：" + "、".join(found))


def inspect(exe, skip=(), more=()):
    """項目ごとの結果 {項目: (合否, 説明)}。外した項目の合否は None"""
    results = {}
    for item in ITEMS:
        if item in skip:
            results[item] = None, ""
            continue
        check = globals()[f"check_{item}"]
        try:
            results[item] = True, (check(exe, more) if item == "dll" else check(exe)) or ""
        except Wrong as reason:
            results[item] = False, str(reason)
        except struct.error:
            results[item] = False, "途中で切れているか、壊れています"
    return results


def use_utf8():
    """Windowsの既定の文字コードでは、日本語を出せないことがある"""
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8")


def add_options(parser):
    parser.add_argument("--skip", nargs="+", default=[], choices=ITEMS, metavar="項目", help="外す項目：" + " ".join(ITEMS))
    parser.add_argument("--dll", nargs="+", default=[], metavar="名前", help="読み込んでよいDLLを足す")


def main():
    use_utf8()
    parser = argparse.ArgumentParser(description="できたexeを調べる")
    parser.add_argument("exe", type=Path)
    add_options(parser)
    options = parser.parse_args()
    print(options.exe.name)
    try:
        exe = Exe(options.exe.read_bytes())
        lists = (("通常", exe.imports()), ("遅延", exe.delay_imports()))
    except Wrong as reason:
        print(f"  不合格  {reason}")
        return 1
    for name, dlls in lists:
        print(f"  読み込むDLL（{name}）：" + ("、".join(dlls) or "なし"))
    results = inspect(exe, options.skip, options.dll)
    for item, (good, note) in results.items():
        mark = {True: "合格  ", False: "不合格", None: "外した"}[good]
        print(f"  {mark}  {ITEMS[item]}" + (f"：{note}" if note else "") + ("" if good else f" [{item}]"))
    failed = sum(good is False for good, _ in results.values())
    skipped = sum(good is None for good, _ in results.values())
    print(f"不合格 {failed}件" + (f"、外した項目 {skipped}件" if skipped else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
