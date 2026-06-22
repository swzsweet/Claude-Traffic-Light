# Claude Traffic Light 🚦

将 Claude Code 的运行状态实时映射为桌面红绿灯硬件外设的视觉反馈。

本工具监听 Claude Code 的生命周期钩子（Hooks），把状态归一化为 5 种“红绿灯语义”，
通过局域网 Wi-Fi（UDP）异步推送到搭载 **ESP8266 + 1.54 寸 IPS 屏幕（ST7789 驱动）** 的硬件上。

## 状态映射

| 物理灯效        | 全局状态 (state)  | 触发的 Claude Hook 事件                 | 业务场景                                   |
| --------------- | ----------------- | --------------------------------------- | ------------------------------------------ |
| 🟡 黄灯闪烁      | `THINKING`        | `PreToolUse`, `UserPromptSubmit`, `PostToolUse` | AI 思考中 / 正在执行工具（Bash/Edit 等）   |
| 🔴 红灯常亮      | `WAITING_USER`    | `PermissionRequest`, `Notification`     | 弹出确认框、等待 [y/n] 决策                 |
| 🔴 红灯闪烁      | `TOOL_ERROR`      | `PostToolUse`（检测到失败时）           | 工具执行失败、命令报错                      |
| 🟢 绿灯常亮      | `TASK_COMPLETE`   | `Stop`                                  | 任务结束，**60 秒后自动释放回 IDLE**       |
| 🟢 绿灯闪烁      | `IDLE`            | 上电 / 超时释放                         | 硬件初始状态 / 空闲等待                     |

> 说明：Claude Code 没有独立的 `PostToolUseFailure` 钩子。工具失败信息随 `PostToolUse`
> 一起送达，`send_signal.py` 会检查载荷（`tool_response.is_error`、非零退出码等），
> 自动将其提升为 `TOOL_ERROR`。

## 架构

```
Claude Code ──hook(stdin JSON)──> send_signal.py ──UDP(纯文本state)──> ESP8266 ──> ST7789 屏幕
```

- **传输用 UDP，fire-and-forget**：钩子运行在 Claude Code 的同步管线中，必须快且绝不阻塞。
  脚本任何异常都会被吞掉并 `exit 0`，不会拖慢或中断 Claude Code。
- **所有计时/动画在设备端本地完成**（闪烁、60 秒自动释放）：即使偶尔丢包，灯效也保持正确。

## 目录结构

```
claude_hooks/
  send_signal.py        # 钩子桥接：stdin -> 映射 -> UDP 发送
  hook_mapping.json     # 事件 -> 状态 映射表
  config.json           # 设备 IP/端口、日志等配置
  test_signal.py        # 手动测试工具（无需运行 Claude Code）
  settings.example.json # 可直接拷入 Claude settings.json 的 hooks 片段
esp8266_firmware/
  claude_traffic_light/
    claude_traffic_light.ino  # ESP8266 + ST7789 固件
```

## 一、PC 端设置（Python 钩子桥接）

1. 需要 Python 3（标准库即可，无需第三方依赖）。

2. 编辑 [claude_hooks/config.json](claude_hooks/config.json)，把 `device_ip` 改为
   ESP8266 上电后串口/屏幕显示的局域网 IP：

   ```json
   {
     "device_ip": "192.168.1.50",
     "device_port": 8266,
     "transport": "udp",
     "timeout_seconds": 1.0,
     "log_enabled": true,
     "log_file": "send_signal.log"
   }
   ```

3. 把 [claude_hooks/settings.example.json](claude_hooks/settings.example.json) 中的
   `hooks` 块合并进你的 Claude Code `settings.json`，并把命令里的脚本路径改成你的实际路径。
   例如脚本放在 `D:\claude-traffic-light-control\claude_hooks\` 时：

   ```json
   "PreToolUse": [{
     "matcher": "Write|Edit|Bash",
     "hooks": [{ "type": "command",
       "command": "python D:\\claude-traffic-light-control\\claude_hooks\\send_signal.py PreToolUse" }]
   }]
   ```

   命令末尾的事件名（如 `PreToolUse`）是显式传给脚本的，最稳妥；脚本也支持从环境变量
   `CLAUDE_HOOK_EVENT` 或载荷字段 `hook_event_name` 兜底解析。

4. （可选）想自定义映射，直接编辑
   [claude_hooks/hook_mapping.json](claude_hooks/hook_mapping.json)。

## 二、设备端设置（ESP8266 固件）

### 接线（NodeMCU / Wemos D1 mini ↔ ST7789 240×240）

| ST7789 引脚    | ESP8266 引脚         | 说明                         |
| -------------- | -------------------- | ---------------------------- |
| VCC            | 3V3                  | 电源 3.3V                    |
| GND            | GND                  | 地                           |
| SCL / SCLK     | D5 (GPIO14)          | 硬件 SPI 时钟（固定）        |
| SDA / MOSI     | D7 (GPIO13)          | 硬件 SPI 数据（固定）        |
| RES / RST      | D1 (GPIO5)           | 复位，对应 `TFT_RST`         |
| DC             | D2 (GPIO4)           | 数据/命令，对应 `TFT_DC`     |
| BLK            | 3V3                  | 背光（常亮）                 |
| CS             | 悬空 或 D8(GPIO15)   | 多数 1.54" 屏无 CS，设 `-1`  |

> 若你的屏有 CS 脚，把 `.ino` 里的 `#define TFT_CS -1` 改为 `15`，并接到 D8。

### 烧录步骤

1. Arduino IDE 安装 **ESP8266 开发板支持包**（开发板管理器 URL：
   `http://arduino.esp8266.com/stable/package_esp8266com_index.json`）。
2. 库管理器安装：**Adafruit ST7735 and ST7789 Library**、**Adafruit GFX Library**。
3. 打开 [esp8266_firmware/claude_traffic_light/claude_traffic_light.ino](esp8266_firmware/claude_traffic_light/claude_traffic_light.ino)，
   在顶部填写 `WIFI_SSID` 与 `WIFI_PASSWORD`。
4. 选择你的开发板（如 NodeMCU 1.0），编译并上传。
5. 上电后屏幕会显示分配到的 IP，把它填回 `config.json` 的 `device_ip`。

> 屏幕方向/颜色不对：调整 `.ino` 中的 `tft.setRotation(2)`；
> 颜色反相时把 `tft.init(...)` 改用 `SPI_MODE3` 或在 init 后调用 `tft.invertDisplay(true)`。

## 三、联调测试

无需启动 Claude Code，直接用测试工具点灯：

```bash
cd claude_hooks

# 发送单个状态
python test_signal.py THINKING

# 指定 IP/端口
python test_signal.py TOOL_ERROR 192.168.1.77 8266

# 依次循环全部 5 种状态，每个 3 秒
python test_signal.py cycle
```

确认硬件正常后，正常使用 Claude Code 即可：思考时黄灯闪、等待确认时红灯亮、
报错时红灯闪、任务结束绿灯常亮 60 秒后回到绿灯慢闪的空闲态。

## 协议说明

设备监听 UDP `8266` 端口，载荷为纯文本状态字符串之一：

```
IDLE | THINKING | WAITING_USER | TOOL_ERROR | TASK_COMPLETE
```

固件也容忍 JSON 包裹（如 `{"state":"THINKING"}`），按关键字匹配解析。

## 故障排查

- **灯不亮**：先用 `test_signal.py` 排除固件/Wi-Fi 问题；确认 PC 与设备在同一局域网，
  且未被防火墙拦截 UDP 8266。
- **钩子没反应**：查看 `claude_hooks/send_signal.log`（`config.json` 中 `log_enabled` 为 true 时生成），
  确认事件是否被收到、映射结果与发送目标。
- **状态不更新但日志显示已发送**：通常是 `device_ip` 填错或设备掉线，UDP 不报错，
  以设备串口日志为准。
