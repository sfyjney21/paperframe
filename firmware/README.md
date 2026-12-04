# PaperFrame ESP32-C3 固件

固件面向 ESP32-C3 SuperMini（4 MB Flash）和屏背丝印为 `SE0398NZ07-FNG-A0` 的 768×552 四色屏。驱动按 JD79665AA 的寄存器说明及样机观测的奇偶行扫描顺序编写。 [JD79665AA 控制器规格书](https://www.good-display.com/companyfile/1421.html)

| 驱动板焊盘 | SuperMini |
| --- | --- |
| 3V3 / GND | 3.3V / GND |
| CLK | GPIO4 |
| DIN | GPIO6 |
| CS | GPIO7 |
| DC | GPIO1 |
| RST | GPIO3 |
| BU | GPIO10 |

## 构建与联调

激活 ESP-IDF v6.0.2 环境，在项目根目录运行以下命令。若在独立 Python 虚拟环境安装了 Pillow，可用 `PAPERFRAME_PYTHON` 指定该环境的 Python。

```sh
python3 -m pip install -r firmware/tools/requirements.txt
./firmware/build.sh
```

构建脚本从 Google Fonts 获取固定版本的 Noto Serif SC，校验 SHA-256 后缓存于 `firmware/.cache/`。可用 `PAPERFRAME_FONT` 指定已有的 Noto Serif SC 可变字体文件。天气和月历点阵在构建目录按需生成。

构建产物位于 `firmware/releases/prototype/`。烧录前确认板型和 Flash 容量，并备份当前 Flash。合并镜像 `paperframe-esp32c3.bin` 的烧录偏移为 `0x0`。

烧录后以 115200 打开 USB 串口。输入 `pattern` 检查四个色区、角标和边框。输入 `pair` 后在小程序内搜索设备，使用串口日志给出的六位配对码，配对窗口为 120 秒。用 `info` 查看联网、显示模式与堆内存信息。

## 天气接口

如需启用天气，在 `firmware/sdkconfig.local` 写入以下配置，替换为你有权使用的 HTTPS 数据服务，再重新构建。

```ini
CONFIG_PAPERFRAME_WEATHER_ENDPOINT="https://weather.example.com/current"
```

相框联网并在小程序保存天气位置后，每 15 分钟查询一次。请求携带 `latitude` 和 `longitude`，响应需提供当前温度，例如 `{"temperature":23.4,"code":3}`。`temperature` 的单位为摄氏度，`code` 为可选的 WMO 天气码。天气供应商密钥保存在你的数据服务上。

若提供七天预报，响应还需包含 `utc_offset_seconds` 及 `daily` 对象。后者包含 `time`、`weather_code`、`temperature_2m_max`、`temperature_2m_min` 四个等长数组。日期格式为 `YYYY-MM-DD`，从当天起提供至少八天，便于设备按当地日期选取从次日起的七天。

`pattern calendar`、`pattern weather` 和 `pattern combined` 可预览布局。天气命令末尾加 `today` 可预览只含当日天气的布局。待办服务见[同步说明](../sync/README.md)。
