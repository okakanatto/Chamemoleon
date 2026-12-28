#!/usr/bin/env python3
"""exeを実際に起動する検査。同じフォルダーに偽のDLLがあっても、読み込まずに起動することと、
続けて開いたファイルが1つの窓にまとまることを確かめる

  python tests/start_test.py Chamemoleon.exe

Windowsで動かす。合格は0、不合格は1、検査が働いている証拠を取れなければ77を返す。
"""
import argparse
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import check_exe

TIME_LIMIT = 30  # 秒
UNPROVEN = 77
LOADER_ERROR = 0xC0000000  # これ以上なら、exeのコードではなくWindowsが起動をやめている
FAKE = b"This is not a DLL.\r\n"


def known_dlls():
    """必ずSystem32から読み込まれるDLL。偽物を置いても読まれないので、検査に使えない"""
    import winreg
    path = r"SYSTEM\CurrentControlSet\Control\Session Manager\KnownDLLs"
    found = set()
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, path) as key:
            for i in range(winreg.QueryInfoKey(key)[1]):
                found.add(str(winreg.EnumValue(key, i)[1]).lower())
    except FileNotFoundError:
        pass
    return found


def start(name, data, fakes=()):
    """空のフォルダーに置いて起動し、終了コードを返す。時間内に終わらなければ None"""
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        exe = Path(folder) / name
        exe.write_bytes(data)
        for fake in fakes:
            (exe.parent / fake).write_bytes(FAKE)
        process = subprocess.Popen([exe, "/smoke"], cwd=folder)
        try:
            return process.wait(TIME_LIMIT)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            return None


def show(code):
    if code is None:
        return f"{TIME_LIMIT}秒たっても終わらない"
    return f"終了コード {code}" if code < LOADER_ERROR else f"終了コード 0x{code:08X}"


def without_flags(data):
    """DependentLoadFlags を0にした写し。印がなければ None"""
    at = check_exe.Exe(data).load_config(check_exe.DEPENDENT_LOAD_FLAGS, "H")[1]
    if at is None:
        return None
    copy = bytearray(data)
    struct.pack_into("<H", copy, at, 0)
    return bytes(copy)


def main():
    check_exe.use_utf8()
    parser = argparse.ArgumentParser(description="exeを実際に起動する検査")
    parser.add_argument("exe", type=Path)
    options = parser.parse_args()
    if sys.platform != "win32":
        print("Windowsで動かしてください")
        return UNPROVEN
    import ctypes
    # 起動できないときに、エラーの画面を出したまま止まらないようにする。起動したexeにも引き継がれる
    ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002 | 0x8000)

    name, data = options.exe.name, options.exe.read_bytes()
    exe = check_exe.Exe(data)
    known = known_dlls()
    fakes = sorted({"dwmapi.dll", *(dll.lower() for dll in exe.imports() + exe.delay_imports())} - known)

    code = start(name, data)
    print(f"{'合格  ' if code == 0 else '不合格'}  そのまま起動する：{show(code)}")
    if code != 0:
        return 1

    reason = gather(name, data)
    print(f"{'不合格' if reason else '合格  '}  ほぼ同時に開いたファイルが、1つの窓にまとまる" + (f"：{reason}" if reason else ""))
    if reason:
        return 1

    print("偽物を置くDLL：" + "、".join(fakes))
    code = start(name, data, fakes)
    print(f"{'合格  ' if code == 0 else '不合格'}  偽のDLLがあっても起動する：{show(code)}")
    if code != 0:
        for fake in fakes:
            print(f"        {fake} だけを置いたとき：{show(start(name, data, [fake]))}")
        return 1

    reason = prove(name, data, fakes)
    if reason:
        print(f"成り立たない  印を消すと、偽のDLLで起動に失敗する：{reason}")
        return UNPROVEN
    print("合格    印を消すと、偽のDLLで起動に失敗する")
    return 0


def gather(name, data):
    """だめなら、その理由を返す"""
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        exe = Path(folder) / name
        exe.write_bytes(data)
        files = [Path(folder) / f"{i} 番.txt" for i in range(3)]
        for file in files:
            file.write_text(file.name, encoding="utf-8")
        processes = [subprocess.Popen([exe, file]) for file in files]
        try:
            limit = time.monotonic() + TIME_LIMIT
            while (left := [each for each in processes if each.poll() is None]) and len(left) > 1 and time.monotonic() < limit:
                time.sleep(0.1)
            if len(left) != 1:
                return f"窓が{len(left)}つになった"
            processes.append(subprocess.Popen([exe, "/new", files[0]]))
            time.sleep(3)
            if any(each.poll() is not None for each in (left[0], processes[-1])):
                return "/new を付けても、別の窓にならない"
            for each in (left[0], processes[-1]):
                subprocess.run(["taskkill", "/PID", str(each.pid)], capture_output=True)  # 閉じるボタンと同じ
                if each.wait(TIME_LIMIT) != 0:
                    return "閉じても、正しく終わらない"
            settings = (Path(folder) / "Chamemoleon.ini").read_text(encoding="utf-8-sig")
            missing = [file.name for file in files if file.name not in settings]
            return f"開いていないファイルがある：{missing}" if missing else ""
        except subprocess.TimeoutExpired:
            return "閉じても終わらない"
        finally:
            for each in processes:
                if each.poll() is None:
                    each.kill()
                    each.wait()


def prove(name, data, fakes):
    """守りを外した写しが、偽のDLLがあるときだけ起動に失敗することを確かめる。証拠を取れなければ、その理由を返す"""
    weak = without_flags(data)
    if weak is None:
        return "DependentLoadFlags の記録がない"
    code = start(name, weak)
    if code != 0:
        return f"印を消しただけで起動しない（{show(code)}）"
    code = start(name, weak, fakes)
    if code == 0:
        return "印を消しても、偽のDLLが読まれなかった"
    if code is None or code < LOADER_ERROR:
        return f"別の理由で終わった（{show(code)}）"
    return ""


if __name__ == "__main__":
    sys.exit(main())
