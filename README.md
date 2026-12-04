# PaperFrame

PaperFrame 是为 768×552 四色圆角墨水屏制作的相框。微信小程序负责裁图、排版和预览，ESP32-C3 固件负责保存照片和刷新屏幕。手机和相框在同一局域网时优先进行加密传图，Wi-Fi 传输失败时可以切回蓝牙续传。

A four-color e-paper photo frame with ESP32-C3 firmware and a WeChat Mini Program for editing and transferring photos.

## 硬件与依赖

- ESP32-C3 SuperMini，4 MB Flash。
- 样机的 768×552 四色圆角墨水屏取自适配华为 nova 14 Pro 的彩显屏手机壳，屏背丝印为 `SE0398NZ07-FNG-A0`。接线和烧录步骤见[固件说明](firmware/README.md)。
- 小程序本地构建使用 Node.js 22 与 npm，真机预览使用微信开发者工具和自己的小程序 AppID。

## 下载与安装

在 [GitHub Releases](../../releases) 下载固件包和小程序包。解压固件包前先确认开发板型号，烧录前备份现有 Flash。接线和烧录偏移见[固件说明](firmware/README.md)。解压小程序包后，用微信开发者工具导入含 `project.config.json` 的目录，填入自己的小程序 AppID 后即可编译和生成真机预览。

## 从源码构建小程序

```sh
npm ci
npm run prepare:mini
```

在微信开发者工具导入项目根目录。用自己的小程序 AppID 生成真机预览。相框刷入配套固件后，在 USB 串口输入 `pair`，再从小程序搜索 `PaperFrame`。

「创作」支持拖动、缩放、旋转、四色量化、抖动和添加文字。照片可存入设备的四个图库槽位，也可立即上屏。预览裁掉圆角，传输帧的四角填白。

「屏幕」可切换照片、天气、照片加天气、日历和待办。月历从周日开始。天气使用你配置的 HTTPS 数据源，可在小程序打开七天预报。Microsoft To Do 使用独立同步服务。自动检查数据时，仅在可见内容变化后刷新墨水屏。

## 项目文档

- [ESP32-C3 接线、构建与天气接口](firmware/README.md)
- [蓝牙与局域网协议](firmware/ble-v1.md)
- [Microsoft To Do 同步](sync/README.md)
- [依赖与授权](来源与授权.md)

## 验证状态

- `npm test` 验证图像处理、蓝牙配网、加密传图、取消和蓝牙续传。推送到 `main` 或向它提交拉取请求时，GitHub Actions 会自动运行这组测试。
- 此源码版已用 ESP-IDF v6.0.2 分别完成默认配置和自定义天气地址的固件构建，生成的 ESP32-C3 镜像通过校验。小程序三页已在模拟环境下加载。源码版的真机配对、传图和刷屏仍待联调。
- 待办服务已用合成数据验证取图、校验与未变化时的响应。接入真实清单需配置自己的 Microsoft 应用与同步服务。

## 维护与授权

用 GitHub Issues 记录问题，从独立分支提交变更，经测试后合并至 `main`。项目自身许可待定。第三方依赖的用途和许可见[来源与授权](来源与授权.md)。
