# 墨水相框 BLE 协议 v1

此文件定义 PaperFrame 小程序与配套 MCU 固件之间的接口。本目录的 ESP32 工程实现该接口。

## GATT

广播名以 `PaperFrame` 开头。可在末尾加设备编号。主服务 UUID 为 `7d889e92-b19c-4334-a0ec-4c25f02187f4`。

| 特征 | UUID | 属性 |
| --- | --- | --- |
| 手机到设备 | `7d889e93-b19c-4334-a0ec-4c25f02187f4` | Write with response |
| 设备到手机 | `7d889e94-b19c-4334-a0ec-4c25f02187f4` | Notify |

设备应要求系统进行已认证加密配对，并通过每台设备唯一的配对凭据绑定所有者。固件须依赖 BLE 堆栈检查当前连接的加密、认证与所有者状态。使用链路安全事件更新状态，在执行状态变更指令前再次检查。状态里的 `secure` 仅用于小程序显示和决定是否允许发送配网指令。样机在 USB 串口输入 `pair` 开放 120 秒配对窗口，系统提示配对时输入串口打印的一次性码。固件只保存一个所有者的绑定。iOS 和 Android 的配对与重连需真机验收。

## 记录

所有数字字段采用小端。每条记录是 5 字节头部加正文。按连接独立缓存分片，断开时丢弃当前连接未收完的记录。每个 GATT 值长度上限由当前 ATT MTU 决定。

| 偏移 | 类型 | 内容 |
| --- | --- | --- |
| 0 | u16 | 正文字节长度，上限 1024 |
| 2 | u8 | 1 为 JSON 指令，2 为二进制照片段，3 为 JSON 应答 |
| 3 | u16 | 请求号，应答回显同一个值 |
| 5 | bytes | 正文 |

JSON 使用 UTF-8。手机逐条发送，请求完成以配套固件应答为准。设备接收照片段时按收到的正文长度定位下一段。默认 MTU 下，同一条记录可以跨多个写入，通知同理。超时后客户端断开并重新读取状态。错误应答形如 `{"ok":false,"error":"中文错误信息"}`，成功应答形如 `{"ok":true,"data":{}}`。

## 指令

JSON 指令以 `action` 字段标明操作。其余字段按表发送。

| 操作 | 参数 | 应答 data |
| --- | --- | --- |
| status | 无 | `version:1`，`secure` 为布尔值，`wifi` 为 offline/joining/online，`mode`、`rotation`、`slot`，`panel` 为 idle/refreshing/complete/error，`weather` 为 null 或对象 |
| display.mode | `mode` 为 photo/weather/combined | 空对象 |
| display.rotation | `degrees` 为 0/90/180/270 | 空对象 |
| display.refresh | 无 | 空对象，表示刷新已排队 |
| photo.next | 无 | 空对象 |
| network.join | `ssid`、`password` 为字符串 | 空对象，表示已受理 |
| weather.location | `latitude`、`longitude` 为数值 | 空对象 |
| weather.update | 无 | 空对象，表示已受理 |
| weather.forecast | `enabled`（布尔值） | 空对象，表示已保存。后续 `status.forecastEnabled` 返回当前设定 |
| photo.start | `slot`、`size`、`checksum`、`format`，可选 `transport: "lan"` | `offset`，设备联网且开启监听时附带 `lan` |
| photo.commit | `checksum`、可选 `show` | `slot`、`checksum`，请求上屏时携带 `showing` |
| photo.cancel | 无 | 空对象 |
| photo.lan.stop | 无 | 空对象 |
| photo.select | `slot` | 空对象，切换到相框模式并显示指定照片 |
| photo.remove | `slot` | 空对象，移除指定照片的图库索引 |

`weather` 包含摄氏 `temperature`、UTC Unix 秒 `updatedAt`、布尔值 `stale` 和可选 WMO 天气码 `code`。`status.weatherConfigured` 表示设备已配置 HTTPS 天气接口。Wi-Fi 仅支持设备实际支持的 2.4 GHz 网络，SSID 为 1–32 个 UTF-8 字节，密码为空表示开放网络，也可使用 8–63 个 UTF-8 字节。经纬度可保存在设备端。图片和 Wi-Fi 密码不得写入日志。

`display.mode` 可用 `calendar` 选择月历。小程序先发送 `calendar.time`，携带整型 Unix 秒 `unix` 和本地相对 UTC 的偏移分钟数 `utcOffsetMinutes`。

支持待办的固件在 `status` 返回 `todo`（`unset`、`waiting`、`ready` 或 `error`）。已配对的小程序可发送 `todo.configure`，携带 HTTPS `url` 和相框专用 `token`。密钥只用于读取画面，不包含 Microsoft 凭据。使用 `display.mode` 的 `todo` 模式显示最近成功同步的画面。

## 四色照片

槽位编号为 0–3。第一版图片格式 `indexed4-msb` 固定为 768×552，按行从左到右打包，每字节从高位到低位存四个像素。索引 0 黑、1 白、2 黄、3 红，配套固件按采购面板规格转换索引和坐标。有效数据 105984 字节。校验使用标准 CRC-32，测试向量 `123456789` 对应 `CBF43926`。

`status.photoSlots` 是按槽位顺序排列的 4 个布尔值。提交照片时传入 `show: false` 只保存到图库，传入 `show: true` 同时切到相框模式并排队刷新。省略 `show` 时沿用当前显示模式。

`photo.start` 采用暂存区写入。相同槽位、长度和校验值可查询并续传，其他参数启动一张新照片。二进制正文为 `u32 offset` 后跟连续像素段，每次应答返回刚确认的下一段起点。连接断开后允许同一所有者继续本次开机内的传输。提交时结合完整长度和校验值确认并原子替换槽位，失败或取消须保留原槽位内容。

## 局域网传图

通过已认证的 BLE 会话请求 `photo.start` 并传入 `transport: "lan"`。回复中的 `lan` 包含 Wi-Fi IPv4 地址 `address`、临时 TCP 端口 `port`、每块明文长度上限 `block`（2048 字节）和十六进制一次性 AES-256-GCM 密钥 `key`。客户端从回复的 `offset` 开始，每块发送密文加 16 字节认证标签。12 字节 nonce 的前 8 字节为零，后 4 字节是从 0 开始递增的小端块编号。附加认证数据是当前块的 4 字节小端偏移。服务器每块回复一个字节，0 表示已写入，1 表示失败。最后一块确认后通过 BLE 提交。

TCP 未连通或中途断开时，客户端可通过 BLE 发 `photo.lan.stop` 关闭监听或传输，再发 `photo.start` 读取已写入偏移，并用 BLE 从该偏移继续。临时密钥和 TCP 监听仅用于一次上传。
