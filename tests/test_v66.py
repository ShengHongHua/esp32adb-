#!/usr/bin/env python3
"""v66 密钥门控系统自动化测试
目标板: ESP32-S3 ADB Remote v66
端口: 80 (主HTTP) / 8081 (文件中转)
用法: .venv/bin/python test_v66.py [ESP32_IP]
"""
import sys, time, json, os
import requests

ESP_IP = sys.argv[1] if len(sys.argv) > 1 else "192.168.4.1"
PORT80 = f"http://{ESP_IP}"
PORT8081 = f"http://{ESP_IP}:8081"
TIMEOUT = 5

passed = 0
failed = 0
skipped = 0

def check(name, condition, detail=""):
    global passed, failed
    if condition:
        passed += 1
        print(f"  ✅ {name}")
    else:
        failed += 1
        print(f"  ❌ {name} — {detail}")

def skip(name, reason):
    global skipped
    skipped += 1
    print(f"  ⏭️  {name} — {reason}")

# ===================== 1. 连通性探测 =====================
print("\n=== 1. 连通性探测 ===")
try:
    r = requests.get(PORT80, timeout=TIMEOUT)
    check("80端口可达", r.status_code == 200, f"status={r.status_code}")
except Exception as e:
    check("80端口可达", False, str(e))
    print("\n⚠️  开发板不可达，后续测试全部跳过。请确认IP和WiFi连接。")
    sys.exit(1)

try:
    r = requests.get(f"{PORT8081}/api/fskey", timeout=TIMEOUT)
    check("8081端口可达", True)
except Exception as e:
    check("8081端口可达", False, str(e))

# ===================== 2. 密钥发放 =====================
print("\n=== 2. 密钥发放 (/api/fskey) ===")
try:
    r = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT)
    check("GET /api/fskey 返回200", r.status_code == 200, f"status={r.status_code}")
    data = r.json()
    check("响应是合法JSON", "ok" in data and "key" in data, str(data))
    check("ok字段为true", data.get("ok") is True)
    key1 = data.get("key", "")
    check("密钥长度16位十六进制", len(key1) == 16 and all(c in "0123456789abcdef" for c in key1), f"key='{key1}' len={len(key1)}")
except Exception as e:
    check("GET /api/fskey", False, str(e))
    key1 = ""

# 连续两次领取应该相同（30秒内未轮换）
if key1:
    try:
        time.sleep(1)
        r2 = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT).json()
        key2 = r2.get("key", "")
        check("1秒后再次领取密钥不变", key1 == key2, f"k1={key1} k2={key2}")
    except Exception as e:
        check("连续领取一致性", False, str(e))

# CORS头检查
try:
    r = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT)
    cors = r.headers.get("Access-Control-Allow-Origin", "")
    check("/api/fskey 带CORS头", cors == "*", f"CORS='{cors}'")
except Exception as e:
    check("CORS头检查", False, str(e))

# ===================== 3. 文件服务器密钥门控 =====================
print("\n=== 3. 文件服务器密钥门控 (8081) ===")
test_data = b"hello v66 test file content"
test_name = "test_v66.txt"

# 3a. 无密钥上传 → 403
try:
    r = requests.post(f"{PORT8081}/upload?name={test_name}", data=test_data, timeout=TIMEOUT)
    check("无密钥上传被拒(403)", r.status_code == 403, f"status={r.status_code}")
except Exception as e:
    check("无密钥上传被拒", False, str(e))

# 3b. 错误密钥上传 → 403
try:
    r = requests.post(f"{PORT8081}/upload?name={test_name}&key=wrongkey1234abcd", data=test_data, timeout=TIMEOUT)
    check("错误密钥上传被拒(403)", r.status_code == 403, f"status={r.status_code}")
except Exception as e:
    check("错误密钥上传被拒", False, str(e))
# 3c. 空密钥上传 → 403
try:
    r = requests.post(f"{PORT8081}/upload?name={test_name}&key=", data=test_data, timeout=TIMEOUT)
    check("空密钥上传被拒(403)", r.status_code == 403, f"status={r.status_code}")
except Exception as e:
    check("空密钥上传被拒", False, str(e))

# 3d. 正确密钥上传 → 成功
if key1:
    try:
        r = requests.post(f"{PORT8081}/upload?name={test_name}&key={key1}", data=test_data, timeout=TIMEOUT)
        check("正确密钥上传成功(200)", r.status_code == 200, f"status={r.status_code} body={r.text[:100]}")
        resp_data = r.json()
        check("上传响应ok=true", resp_data.get("ok") is True, str(resp_data))
        check("上传响应包含文件名", resp_data.get("name") == test_name, str(resp_data))
        check("上传响应包含大小", resp_data.get("size") == len(test_data), f"expected={len(test_data)} got={resp_data.get('size')}")
    except Exception as e:
        check("正确密钥上传", False, str(e))
else:
    skip("正确密钥上传", "未获取到密钥")

# 3e. 无密钥下载 → 403
try:
    r = requests.get(f"{PORT8081}/file/{test_name}", timeout=TIMEOUT)
    check("无密钥下载被拒(403)", r.status_code == 403, f"status={r.status_code}")
except Exception as e:
    check("无密钥下载被拒", False, str(e))

# 3f. 错误密钥下载 → 403
try:
    r = requests.get(f"{PORT8081}/file/{test_name}?key=badkey000000", timeout=TIMEOUT)
    check("错误密钥下载被拒(403)", r.status_code == 403, f"status={r.status_code}")
except Exception as e:
    check("错误密钥下载被拒", False, str(e))

# 3g. 正确密钥下载 → 内容一致
if key1:
    try:
        r = requests.get(f"{PORT8081}/file/{test_name}?key={key1}", timeout=TIMEOUT)
        check("正确密钥下载成功(200)", r.status_code == 200, f"status={r.status_code}")
        check("下载内容与上传一致", r.content == test_data, f"got {len(r.content)} bytes")
    except Exception as e:
        check("正确密钥下载", False, str(e))
# ===================== 4. 80端口API密钥门控 =====================
print("\n=== 4. 80端口API密钥门控 ===")
# 4a. /api/download 无密钥 → 403
try:
    r = requests.get(f"{PORT80}/api/download?path=/sdcard/test.txt", timeout=TIMEOUT)
    check("/api/download无密钥被拒(403)", r.status_code == 403, f"status={r.status_code}")
except Exception as e:
    check("/api/download无密钥被拒", False, str(e))

# 4b. /api/upload 无密钥 → 403
try:
    r = requests.post(f"{PORT80}/api/upload?path=/data/local/tmp/x", data=b"x", timeout=TIMEOUT)
    check("/api/upload无密钥被拒(403)", r.status_code == 403, f"status={r.status_code}")
except Exception as e:
    check("/api/upload无密钥被拒", False, str(e))

# 4c. /api/download 错误密钥 → 403
try:
    r = requests.get(f"{PORT80}/api/download?path=/sdcard/t&key=000000000", timeout=TIMEOUT)
    check("/api/download错误密钥被拒(403)", r.status_code == 403, f"status={r.status_code}")
except Exception as e:
    check("/api/download错误密钥被拒", False, str(e))

# ===================== 5. 极端输入测试 =====================
print("\n=== 5. 极端输入 ===")
if key1:
    # 5a. 超长文件名
    long_name = "A" * 200 + ".txt"
    try:
        r = requests.post(f"{PORT8081}/upload?name={long_name}&key={key1}", data=b"x", timeout=TIMEOUT)
        check("超长文件名不崩溃", r.status_code in (200, 400, 500), f"status={r.status_code}")
    except Exception as e:
        check("超长文件名不崩溃", False, str(e))

    # 5b. 特殊字符文件名
    special_name = "test<script>alert(1)</script>.txt"
    try:
        r = requests.post(f"{PORT8081}/upload?name={special_name}&key={key1}", data=b"x", timeout=TIMEOUT)
        check("XSS注入文件名不崩溃", r.status_code in (200, 400, 500), f"status={r.status_code}")
    except Exception as e:
        check("XSS注入文件名不崩溃", False, str(e))

    # 5c. 空body上传
    try:
        r = requests.post(f"{PORT8081}/upload?name=empty.txt&key={key1}", data=b"", timeout=TIMEOUT)
        check("空body上传处理正常", r.status_code in (200, 400, 500), f"status={r.status_code}")
    except Exception as e:
        check("空body上传处理正常", False, str(e))

    # 5d. 超大文件(9MB,超8MB上限) → 应被拒绝
    big_data = b"X" * (9 * 1024 * 1024)
    try:
        r = requests.post(f"{PORT8081}/upload?name=big.bin&key={key1}", data=big_data, timeout=30)
        check("超8MB文件被拒", r.status_code == 500, f"status={r.status_code}")
    except Exception as e:
        check("超8MB文件被拒", False, str(e))

    # 5e. 不存在的文件下载
    try:
        r = requests.get(f"{PORT8081}/file/nonexist.bin?key={key1}", timeout=TIMEOUT)
        check("下载不存在文件返回404", r.status_code == 404, f"status={r.status_code}")
    except Exception as e:
        check("下载不存在文件返回404", False, str(e))

    # 5f. 路径遍历尝试
    try:
        r = requests.get(f"{PORT8081}/file/../../../etc/passwd?key={key1}", timeout=TIMEOUT)
        check("路径遍历被拦截", r.status_code in (400, 403, 404, 500), f"status={r.status_code}")
    except Exception as e:
        check("路径遍历被拦截", False, str(e))

# 5g. 缺少name参数
if key1:
    try:
        r = requests.post(f"{PORT8081}/upload?key={key1}", data=b"x", timeout=TIMEOUT)
        check("缺少name参数返回400", r.status_code == 400, f"status={r.status_code}")
    except Exception as e:
        check("缺少name参数返回400", False, str(e))

# ===================== 6. 密钥轮换窗口 =====================
print("\n=== 6. 密钥轮换窗口 ===")
if key1:
    # 先领一次确保计时刷新
    requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT)
    print("  ⏳ 等待31秒观察密钥是否轮换...")
    time.sleep(31)
    try:
        r = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT)
        new_key = r.json().get("key", "")
        check("31秒后密钥已轮换", new_key != key1, f"old={key1} new={new_key}")
        # 旧密钥在上一轮窗口内仍应有效
        if new_key and new_key != key1:
            r2 = requests.post(f"{PORT8081}/upload?name=rotate_test.txt&key={key1}", data=b"old_key_test", timeout=TIMEOUT)
            check("旧密钥在窗口期内仍可用", r2.status_code == 200, f"status={r2.status_code}")
    except Exception as e:
        check("密钥轮换检测", False, str(e))

# ===================== 7. 超时停服与复活 =====================
print("\n=== 7. 超时停服与复活 ===")
print("  ⏳ 停止领取密钥，等待35秒触发超时停服...")
time.sleep(35)
try:
    r = requests.get(f"{PORT8081}/api/fskey", timeout=TIMEOUT)
    check("超时后8081端口不可达或报错", r.status_code != 200 or not r.text, f"status={r.status_code}")
except requests.exceptions.ConnectionError:
    check("超时后8081端口不可达(连接拒绝)", True)
except Exception as e:
    check("超时后8081状态异常", True, f"({type(e).__name__})")

# 通过80端口重新领取密钥 → 应触发复活
try:
    r = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT)
    revive_key = r.json().get("key", "")
    check("通过80端口领取密钥触发复活", len(revive_key) == 16, f"key='{revive_key}'")
    time.sleep(2)  # 给复活一点时间
    r2 = requests.get(f"{PORT8081}/api/fskey", timeout=TIMEOUT)
    check("复活后8081端口恢复服务", r2.status_code == 200, f"status={r2.status_code}")
except Exception as e:
    check("复活检测", False, str(e))

# ===================== 8. 停服后文件清除确认 =====================
print("\n=== 8. 停服后文件清除确认 ===")
# 第7节刚经历停服+复活，此前上传的测试文件应已被清空，不留痕迹
try:
    cur = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT).json().get("key", "")
    time.sleep(1)
    r = requests.get(f"{PORT8081}/file/{test_name}?key={cur}", timeout=TIMEOUT)
    check("停服复活后旧文件已被清除(404)", r.status_code == 404, f"status={r.status_code}")
except Exception as e:
    check("停服后文件清除", False, str(e))

# ===================== 9. 二进制完整性与边界大小 =====================
print("\n=== 9. 二进制完整性与边界大小 ===")
if key1:
    cur = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT).json().get("key", "")
    # 9a. 全字节集二进制逐字节校验
    binary_data = bytes(range(256)) * 64  # 16KB，覆盖0x00-0xFF全部字节
    try:
        requests.post(f"{PORT8081}/upload?name=binary.bin&key={cur}", data=binary_data, timeout=TIMEOUT)
        r = requests.get(f"{PORT8081}/file/binary.bin?key={cur}", timeout=TIMEOUT)
        check("二进制内容逐字节一致", r.content == binary_data, f"sent={len(binary_data)} got={len(r.content)}")
    except Exception as e:
        check("二进制完整性", False, str(e))
    # 9b. 恰好8MB（边界，条件为>8MB才拒，等于应放行）
    exact_8mb = b"Z" * (8 * 1024 * 1024)
    try:
        r = requests.post(f"{PORT8081}/upload?name=exact8mb.bin&key={cur}", data=exact_8mb, timeout=60)
        check("恰好8MB允许上传(边界)", r.status_code == 200, f"status={r.status_code}")
    except Exception as e:
        check("恰好8MB边界", False, str(e))
else:
    skip("二进制/边界测试", "未获取到密钥")

# ===================== 10. 同名文件覆盖 =====================
print("\n=== 10. 同名文件覆盖 ===")
if key1:
    cur = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT).json().get("key", "")
    try:
        requests.post(f"{PORT8081}/upload?name=dup.txt&key={cur}", data=b"first_version", timeout=TIMEOUT)
        r2 = requests.post(f"{PORT8081}/upload?name=dup.txt&key={cur}", data=b"second_version", timeout=TIMEOUT)
        check("同名重复上传成功(覆盖)", r2.status_code == 200, f"status={r2.status_code}")
        r3 = requests.get(f"{PORT8081}/file/dup.txt?key={cur}", timeout=TIMEOUT)
        check("覆盖后内容为最新版本", r3.content == b"second_version", f"got={r3.content!r}")
    except Exception as e:
        check("同名覆盖", False, str(e))
else:
    skip("同名覆盖", "未获取到密钥")

# ===================== 11. 畸形密钥处理 =====================
print("\n=== 11. 畸形密钥处理 ===")
for label, badkey in [
    ("超长密钥(1000字符)", "a" * 1000),
    ("特殊字符密钥", "<script>alert(1)</script>"),
    ("纯空格密钥", "   "),
    ("Unicode密钥", "密钥🔑key"),
    ("null字节密钥", "ab\x00cd"),
]:
    try:
        r = requests.post(f"{PORT8081}/upload?name=x.txt&key={requests.utils.quote(badkey)}", data=b"x", timeout=TIMEOUT)
        check(f"{label}被拒(403/400)", r.status_code in (400, 403), f"status={r.status_code}")
    except Exception as e:
        check(f"{label}", False, str(e))

# ===================== 12. HTTP方法错误 =====================
print("\n=== 12. HTTP方法错误 ===")
if key1:
    cur = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT).json().get("key", "")
    try:
        r = requests.get(f"{PORT8081}/upload?name=x&key={cur}", timeout=TIMEOUT)
        check("GET /upload 被拒(非200)", r.status_code in (400, 404, 405, 501), f"status={r.status_code}")
    except Exception as e:
        check("GET /upload", False, str(e))
    try:
        r = requests.post(f"{PORT8081}/file/binary.bin?key={cur}", data=b"x", timeout=TIMEOUT)
        check("POST /file/* 被拒(非200)", r.status_code in (400, 404, 405, 501), f"status={r.status_code}")
    except Exception as e:
        check("POST /file", False, str(e))
else:
    skip("HTTP方法错误", "未获取到密钥")

# ===================== 13. 并发请求压力 =====================
print("\n=== 13. 并发请求压力 ===")
if key1:
    import threading
    cur = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT).json().get("key", "")
    existing = ["binary.bin", "exact8mb.bin", "dup.txt"]  # 复用已有槽位，不新增
    results = {"ok": 0, "fail": 0}
    lock = threading.Lock()
    def worker(i):
        try:
            r = requests.post(f"{PORT8081}/upload?name={existing[i % 3]}&key={cur}",
                              data=f"payload{i}".encode(), timeout=15)
            with lock:
                if r.status_code == 200:
                    results["ok"] += 1
                else:
                    results["fail"] += 1
        except Exception:
            with lock:
                results["fail"] += 1
    threads = [threading.Thread(target=worker, args=(i,)) for i in range(12)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    check("12并发上传全部正常响应", results["fail"] == 0, f"ok={results['ok']} fail={results['fail']}")
else:
    skip("并发测试", "未获取到密钥")

# ===================== 14. 文件数量上限 =====================
print("\n=== 14. 文件数量上限 (MAX_FILES=4) ===")
print("  ⏳ 停止领取35秒，触发停服清空已有文件...")
time.sleep(35)
try:
    cur = requests.get(f"{PORT80}/api/fskey", timeout=TIMEOUT).json().get("key", "")
    time.sleep(2)
    ok_count = 0
    for i in range(4):
        r = requests.post(f"{PORT8081}/upload?name=slot_{i}.txt&key={cur}", data=b"data", timeout=TIMEOUT)
        if r.status_code == 200:
            ok_count += 1
    check("前4个文件上传成功", ok_count == 4, f"成功{ok_count}/4")
    r = requests.post(f"{PORT8081}/upload?name=slot_4.txt&key={cur}", data=b"data", timeout=TIMEOUT)
    check("第5个文件被拒(超出上限)", r.status_code == 500, f"status={r.status_code}")
except Exception as e:
    check("文件数量上限", False, str(e))

# ===================== 汇总 =====================
print(f"\n{'='*50}")
print(f"📊 测试结果: ✅ {passed} 通过 | ❌ {failed} 失败 | ⏭️  {skipped} 跳过")
print(f"{'='*50}")
sys.exit(0 if failed == 0 else 1)
