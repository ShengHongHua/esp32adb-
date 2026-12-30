#!/bin/bash
# v66 本地模拟环境自动化测试运行器
# 用法: bash run_mock_test.sh
set -e
TESTDIR="$(cd "$(dirname "$0")" && pwd)"
cd "$TESTDIR"

echo "[runner] 启动 mock 服务器..."
./.venv/bin/python mock_server.py &
MOCK_PID=$!
sleep 2

if ! kill -0 $MOCK_PID 2>/dev/null; then
    echo "[FATAL] mock_server 启动失败"
    exit 1
fi
echo "[runner] mock 服务器已启动 (PID=$MOCK_PID, 端口 18080/18081)"
echo "=================================================="

# 用 sed 把测试脚本里的端口替换成 mock 端口，然后执行
sed 's|PORT80 = f"http://{ESP_IP}"|PORT80 = f"http://{ESP_IP}:28080"|;s|PORT8081 = f"http://{ESP_IP}:8081"|PORT8081 = f"http://{ESP_IP}:28081"|' test_v66.py > /tmp/test_v66_mock_run.py

RC=0
./.venv/bin/python /tmp/test_v66_mock_run.py 127.0.0.1 || RC=$?

echo ""
echo "[runner] 清理 mock 服务器..."
kill $MOCK_PID 2>/dev/null || true
wait $MOCK_PID 2>/dev/null || true
rm -f /tmp/test_v66_mock_run.py

echo "[runner] 测试退出码: $RC"
exit $RC
