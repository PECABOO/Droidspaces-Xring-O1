#!/usr/bin/env python3
"""check-reg.py — Wine/Windows .reg 文件（Registry Editor 5.00）语法校验器

用途：PC 侧离线校验 u2604-wine-polish 渲染出的 .reg，避免上机后才发现语法错误。
用法：
    python3 tools/check-reg.py file1.reg file2.reg ...
退出码：0 全部通过 / 1 有失败

支持的 value 形式：
    "名称"="字符串"           REG_SZ
    "名称"="字符串"            带转义 \" 与 \\
    @="字符串"                默认值
    "名称"=dword:xxxxxxxx     REG_DWORD（8 位十六进制）
    "名称"=hex:..,..          REG_BINARY
    "名称"=hex(b):..,..       REG_QWORD
    "名称"=hex(2):..,..       REG_EXPAND_SZ（UTF-16LE，双 NUL 结尾）
    "名称"=hex(7):..,..       REG_MULTI_SZ（UTF-16LE，双 NUL 结尾）
    "名称"=hex(xxxx):..,..    任意 REG_* 类型
    [-HKEY_...]               删除整键
键续行（"key1"\\ "key2" 形式的多行 REG_SZ 续行）本工具按普通行处理并报错，
因为 u2604 的模板不使用多行字符串（跨设备传输容易被换行差异破坏）。
"""

import sys
import codecs

HEX_NAME = {
    1: "REG_SZ(hex)",
    2: "REG_EXPAND_SZ",
    3: "REG_BINARY",
    4: "REG_DWORD_LE",
    5: "REG_DWORD_BE",
    6: "REG_LINK",
    7: "REG_MULTI_SZ",
    8: "REG_RESOURCE_LIST",
    9: "REG_FULL_RESOURCE_DESCRIPTOR",
    10: "REG_RESOURCE_REQUIREMENTS_LIST",
    11: "REG_QWORD_LE",
}


class RegError(Exception):
    pass


def check_bytes(name, raw):
    """检查文件字节：BOM / 非法控制字符 / 行尾一致性"""
    problems = []
    bom = None
    if raw.startswith(codecs.BOM_UTF8):
        bom = "utf-8-sig"
        text = raw.decode("utf-8-sig", errors="replace")
    elif raw.startswith(codecs.BOM_UTF16_LE) or raw.startswith(codecs.BOM_UTF16_BE):
        bom = "utf-16"
        text = raw.decode("utf-16", errors="replace")
    else:
        try:
            text = raw.decode("ascii")
        except UnicodeDecodeError:
            try:
                text = raw.decode("utf-8")
                problems.append("non-ascii-utf8: 文件含非 ASCII 字符（按 UTF-8 解码成功）；"
                                "注释行允许中文，但 value 数据必须保持 ASCII")
            except UnicodeDecodeError as exc:
                raise RegError("无法按 ascii/utf-8/utf-16 解码: %s" % exc) from exc
    for i, ch in enumerate(text):
        o = ord(ch)
        if o < 32 and ch not in ("\n", "\r", "\t"):
            problems.append("ctrl-char: 第 %d 个字节附近发现控制字符 0x%02x（建议清理）"
                            % (i + 1, o))
            break
    return text, bom, problems


def parse_reg(text, name):
    errs = []
    warns = []
    lines = text.split("\n")
    if not lines:
        raise RegError("空文件")
    first = lines[0].strip()
    if first == "REGEDIT4":
        warns.append("legacy REGEDIT4 头（16-bit 格式），建议用 Registry Editor 5.00")
    elif not first.startswith("Windows Registry Editor Version"):
        errs.append("第 1 行必须是 'Windows Registry Editor Version 5.00'，实际: %r" % first)

    current_key = None
    seen_values = {}
    seen_keys = set()
    n_values = 0
    in_hex_cont = False

    for idx, line in enumerate(lines[1:], start=2):
        s = line.strip()
        if in_hex_cont:
            # hex 数据续行（模板不使用，但为了兼容仍做基本检查）
            if s.startswith("\\"):
                continue
            in_hex_cont = False
        if s == "":
            continue
        if s.startswith(";"):
            continue

        if s.startswith("["):
            # 键行（含删除键 [-...]）
            if not s.endswith("]"):
                errs.append("第 %d 行: 键行未以 ] 结尾: %r" % (idx, s))
                current_key = None
                continue
            key = s[1:-1].strip()
            dele = False
            if key.startswith("-"):
                dele = True
                key = key[1:]
            if not (key.startswith("HKEY_") or key.startswith("-")):
                errs.append("第 %d 行: 键名未以 HKEY_ 开头: %r" % (idx, key))
            if dele:
                key = key[1:] if key.startswith("HKEY_") else key
            if key in seen_keys:
                warns.append("第 %d 行: 键重复出现（允许，值会合并）: %r" % (idx, key))
            seen_keys.add(key)
            if not dele and key in seen_values:
                warns.append("第 %d 行: 键第二次出现，沿用之前的值集合: %r" % (idx, key))
            if not dele:
                seen_values.setdefault(key, set())
            current_key = key
            continue

        # value 行
        if current_key is None:
            errs.append("第 %d 行: 出现在任何键之前的 value 行: %r" % (idx, s))
            continue

        if s.startswith("\\"):
            errs.append("第 %d 行: 孤立的多行字符串续行（模板不支持）: %r" % (idx, s))
            continue

        if s.startswith("@="):
            vname = "@"
            body = s[2:]
        elif s.startswith('"'):
            end = _find_quote_end(s)
            if end is None:
                errs.append("第 %d 行: 引号不配对: %r" % (idx, s))
                continue
            vname = s[1:end]
            body = s[end + 1:]
            if not body.startswith("="):
                errs.append("第 %d 行: 名称后缺少 =: %r" % (idx, s))
                continue
            body = body[1:]
        else:
            errs.append("第 %d 行: 无法识别的行（应以 [、\"、@= 或 ; 开头）: %r" % (idx, s))
            continue

        if vname in seen_values.get(current_key, set()):
            errs.append("第 %d 行: 键 %r 内 value 重复定义: %r" % (idx, current_key, vname))
        seen_values.setdefault(current_key, set()).add(vname)
        n_values += 1

        try:
            _check_value(idx, vname, body, errs, warns)
        except RegError as exc:
            errs.append("第 %d 行: %s" % (idx, exc))

    return errs, warns, n_values, len(seen_keys)


def _find_quote_end(s):
    """返回与开头的 " 配对的结束下标（考虑 \\" 转义）"""
    i = 1
    n = len(s)
    while i < n:
        c = s[i]
        if c == "\\":
            i += 2
            continue
        if c == '"':
            return i
        i += 1
    return None


def _check_value(idx, vname, body, errs, warns):
    if body == "":
        errs.append("value %r 缺少数据体" % vname)
        return
    if body.startswith('"'):
        if len(body) < 2 or not body.endswith('"'):
            errs.append("value %r: 字符串未闭合: %r" % (vname, body))
            return
        inner = body[1:-1]
        if '"' in inner:
            errs.append("value %r: 字符串内部有未转义的引号" % vname)
        if "\r" in inner or "\n" in inner:
            errs.append("value %r: 字符串内含原始换行" % vname)
        return
    if body.startswith("dword:"):
        payload = body[6:]
        if len(payload) != 8 or any(c not in "0123456789abcdefABCDEF" for c in payload):
            errs.append("value %r: dword 必须是 8 位十六进制，实际: %r" % (vname, payload))
        return
    m = None
    if body.startswith("hex:"):
        m = (None, body[4:])
    elif body.startswith("hex(") and body[4:5].isdigit():
        close = body.find("):")
        if close < 0:
            raise RegError("value %r: hex( 类型缺少右括号" % vname)
        try:
            htype = int(body[4:close])
        except ValueError:
            raise RegError("value %r: hex( 类型号非法: %r" % (vname, body[4:close]))
        m = (htype, body[close + 2:])
    if m is None:
        errs.append("value %r: 不支持的数据形式: %r" % (vname, body))
        return
    htype, payload = m
    if payload == "":
        errs.append("value %r: hex 数据为空（至少需要双 NUL）" % vname)
        return
    parts = payload.split(",")
    for j, p in enumerate(parts):
        p = p.strip()
        if len(p) != 2 or any(c not in "0123456789abcdefABCDEF" for c in p):
            errs.append("value %r: 第 %d 个 hex 字节非法: %r" % (vname, j + 1, p))
            return
    data = bytes(int(p, 16) for p in parts)
    if htype in (2, 7):
        # UTF-16LE 字符串族：长度为偶数，且以双 NUL 结尾
        if len(data) % 2 != 0:
            errs.append("value %r: %s 长度应为偶数字节，实际 %d"
                        % (vname, HEX_NAME.get(htype, "hex(%d)" % htype), len(data)))
            return
        if not data.endswith(b"\x00\x00"):
            errs.append("value %r: %s 必须以双 NUL 结尾"
                        % (vname, HEX_NAME.get(htype, "hex(%d)" % htype)))
            return
        try:
            text = data[:-2].decode("utf-16-le")
        except UnicodeDecodeError as exc:
            raise RegError("value %r: UTF-16LE 解码失败: %s" % (vname, exc)) from exc
        if htype == 7:
            items = text.split("\x00")
            if items[-1] == "":
                items = items[:-1]
            if any(it == "" for it in items):
                errs.append("value %r: REG_MULTI_SZ 含空元素: %r" % (vname, items))
            if any("\x00" in it for it in items):
                errs.append("value %r: REG_MULTI_SZ 含多余 NUL" % vname)
        else:
            warns.append("value %r: REG_EXPAND_SZ=%r" % (vname, text))


def main(argv):
    if not argv:
        print("用法: check-reg.py file1.reg [file2.reg ...]")
        return 2
    rc = 0
    for path in argv:
        with open(path, "rb") as fh:
            raw = fh.read()
        try:
            text, bom, byte_problems = check_bytes(path, raw)
        except RegError as exc:
            print("REGCHECK %s FAIL %s" % (path, exc))
            rc = 1
            continue
        try:
            errs, warns, n_values, n_keys = parse_reg(text, path)
        except RegError as exc:
            print("REGCHECK %s FAIL %s" % (path, exc))
            rc = 1
            continue
        for w in byte_problems:
            print("REGCHECK %s WARN %s" % (path, w))
        for w in warns:
            print("REGCHECK %s WARN %s" % (path, w))
        if errs:
            for e in errs:
                print("REGCHECK %s FAIL %s" % (path, e))
            rc = 1
        else:
            print("REGCHECK %s OK keys=%d values=%d bom=%s"
                  % (path, n_keys, n_values, bom or "none"))
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
