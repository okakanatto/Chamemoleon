#!/usr/bin/env python3
"""check_exe.py の試験。合格するexeの写しを1か所ずつ壊し、その項目だけが不合格になることを確かめる

  python tests/check_exe_test.py Chamemoleon.exe [--skip 項目 ...] [--dll 名前 ...]
"""
import argparse
import struct
import sys
from pathlib import Path

import check_exe
from check_exe import Exe, Wrong


class Copy:
    """書き換えるための写し"""

    def __init__(self, data):
        self.data = bytearray(data)
        self.exe = Exe(data)

    def write(self, form, at, *values):
        struct.pack_into("<" + form, self.data, at, *values)

    def clear(self, form, at, bits):
        self.write(form, at, self.exe.read(form, at)[0] & ~bits)

    def replace(self, old, new):
        """同じ長さで置き換える。長さが変わると、後ろの位置がすべてずれるため"""
        if len(old) != len(new) or old not in self.data:
            raise ValueError(f"置き換えられません：{old!r}")
        self.data = self.data.replace(old, new)

    def hide_resource(self, kind):
        """種類の番号を変えて、見つからなくする"""
        top = self.exe.place(self.exe.directory(check_exe.RESOURCE)[0])
        named, numbered = self.exe.read("HH", top + 12)
        for at in range(top + 16, top + 16 + 8 * (named + numbered), 8):
            if self.exe.read("I", at)[0] == kind:
                self.write("I", at, 999)

    def spare(self, size):
        """自由に書いてよい場所の (番地, 位置)。いちばん大きなアイコンの絵をつぶして使う"""
        pictures = [data for group in self.exe.resources(check_exe.RT_ICON).values() for data in group]
        at = self.exe.data.index(max(pictures, key=len))
        for _, start, length, offset in self.exe.sections:
            if offset <= at < offset + length - size:
                return at - offset + start, at
        raise ValueError("書ける場所がありません")

    def add_delay_import(self, name):
        rva, at = self.spare(128)
        self.data[at:at + 128] = bytes(128)
        self.write("II", at, 1, rva + 64)
        self.data[at + 64:at + 64 + len(name)] = name
        self.write("II", self.exe.optional + 112 + 8 * check_exe.DELAY_IMPORT, rva, 64)


def flags(bits):
    return lambda copy: copy.clear("H", copy.exe.optional + 70, bits)


def swap(old, new):
    return lambda copy: copy.replace(old, new)


def rename_import(new):
    """読み込むDLLのうち、名前の長さが足りるものを書き換える"""
    def change(copy):
        old = next(name for name in copy.exe.imports() if len(name) >= len(new)).encode()
        copy.replace(old + b"\0", new.ljust(len(old) + 1, b"\0"))
    return change


def add_tail(tail):
    return lambda copy: copy.data.extend(tail)


def load_config(offset, form):
    return lambda copy: copy.write(form, copy.exe.load_config(offset, form)[1], 0)


def drop_cet(copy):
    for at, _ in copy.exe.debug(check_exe.EX_DLL_CHARACTERISTICS):
        copy.clear("I", at, 1)


def add_folder_to_pdb(copy):
    for at, _ in copy.exe.debug(check_exe.CODEVIEW):
        copy.data[at + 24:at + 27] = b"D:\\"


def leave_sign_in_pdb(copy):
    for at, _ in copy.exe.debug(check_exe.CODEVIEW):
        copy.data[at + 24:at + 25] = b"%"


# (壊し方, 不合格になるべき項目, 書き換え)
CASES = (
    ("何も変えない", "", lambda copy: None),
    ("別のCPU用にする", "x64", lambda copy: copy.write("H", copy.exe.header + 4, 0x14C)),
    ("5MBを超えさせる", "size", lambda copy: copy.data.extend(bytes(check_exe.MAX_SIZE + 1 - len(copy.data)))),
    ("DYNAMIC_BASE を消す", "aslr", flags(0x40)),
    ("HIGH_ENTROPY_VA を消す", "aslr", flags(0x20)),
    ("再配置の情報がないことにする", "aslr", lambda copy: copy.write("H", copy.exe.header + 22, copy.exe.traits | 1)),
    ("NX_COMPAT を消す", "nx", flags(0x100)),
    ("GUARD_CF を消す", "cfg", flags(0x4000)),
    ("GuardFlags を0にする", "cfg", load_config(check_exe.GUARD_FLAGS, "I")),
    ("CFGの関数の数を0にする", "cfg", load_config(check_exe.GUARD_FUNCTION_COUNT, "Q")),
    ("CET_COMPAT を消す", "cet", drop_cet),
    ("DependentLoadFlags を0にする", "loadflags", load_config(check_exe.DEPENDENT_LOAD_FLAGS, "H")),
    ("PDBの記録にフォルダー名を入れる", "pdb", add_folder_to_pdb),
    ("PDBの記録に置き換えの記号を残す", "pdb", leave_sign_in_pdb),
    ("マニフェストをなくす", "manifest", lambda copy: copy.hide_resource(check_exe.RT_MANIFEST)),
    ("comctl32 を v5 にする", "manifest", swap(b'version="6.0.0.0"', b'version="5.0.0.0"')),
    ("PerMonitorV2 を外す", "manifest", swap(b">PerMonitorV2", b">PerMonitorV1")),
    ("権限の昇格を求める", "manifest", swap(b'"asInvoker"', b'"asInvokes"')),
    ("longPathAware の名前空間を違える", "manifest", swap(b'<longPathAware xmlns="http://schemas.microsoft.com/SMI/2016/', b'<longPathAware xmlns="http://schemas.microsoft.com/SMI/2005/')),
    ("supportedOS を違える", "manifest", swap(b"{8e0f7a12-", b"{8e0f7a13-")),
    ("マニフェストをXMLとして壊す", "manifest", swap(b"</assembly>", b"</assemblx>")),
    ("アイコンをなくす", "icon", lambda copy: copy.hide_resource(check_exe.RT_GROUP_ICON)),
    ("アイコンの絵をなくす", "icon", lambda copy: copy.hide_resource(check_exe.RT_ICON)),
    ("バージョン情報をなくす", "version", lambda copy: copy.hide_resource(check_exe.RT_VERSION)),
    ("説明を変える", "version", swap("テキスト".encode("utf-16-le"), "ノートの".encode("utf-16-le"))),
    ("知らないDLLを読み込む", "dll", rename_import(b"other.dll")),
    ("知らないDLLを遅延で読み込む", "dll", lambda copy: copy.add_delay_import(b"other.dll")),
    ("許したDLLを遅延で読み込む", "", lambda copy: copy.add_delay_import(b"USER32.dll")),
    ("通信用のDLLを読み込む", "dll network", rename_import(b"WS2_32.dll")),
    ("通信用のDLLを遅延で読み込む", "dll network", lambda copy: copy.add_delay_import(b"WINHTTP.dll")),
    ("通信用のDLLの名前を入れる（ASCII）", "network", add_tail(b"\0WinInet\0")),
    ("通信用のDLLの名前を入れる（UTF-16）", "network", add_tail("\0urlmon.dll\0".encode("utf-16-le"))),
    ("似た言葉を入れる", "", add_tail(b"\0mywebiolib\0" + "mywebiolib\0".encode("utf-16-le"))),
)


def main():
    check_exe.use_utf8()
    parser = argparse.ArgumentParser(description="check_exe.py の試験")
    parser.add_argument("exe", type=Path)
    check_exe.add_options(parser)
    options = parser.parse_args()
    data = options.exe.read_bytes()
    failures = tried = 0

    def report(good, name, note):
        nonlocal failures, tried
        tried += 1
        failures += not good
        print(f"  {'合格  ' if good else '不合格'}  {name} → {note}")

    for name, expected, change in CASES:
        if set(expected.split()) & set(options.skip):
            print(f"  外した  {name}")
            continue
        copy = Copy(data)
        change(copy)
        results = check_exe.inspect(Exe(bytes(copy.data)), options.skip, options.dll)
        failed = {item for item, (good, _) in results.items() if good is False}
        note = "、".join(f"{item}：{results[item][1]}" for item in sorted(failed)) or "すべて合格"
        report(failed == set(expected.split()), name, note)

    # 途中で切れたものでも、異常終了せずに断る
    for name, broken in (("空のファイル", b""), ("exeでないもの", b"text" * 100), ("途中で切れたもの", data[:len(data) // 2]), ("見出しだけのもの", data[:0x120])):
        try:
            exe = Exe(broken)
            exe.imports()
            exe.delay_imports()
            failed = [item for item, (good, _) in check_exe.inspect(exe, options.skip, options.dll).items() if good is False]
            report(bool(failed), name, "、".join(failed) or "すべて合格")
        except Wrong as reason:
            report(True, name, reason)

    print(f"{tried}件のうち、不合格 {failures}件")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
