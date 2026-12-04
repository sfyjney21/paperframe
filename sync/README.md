# Microsoft To Do 同步

同步服务读取指定清单，生成 768×552 的四色像素帧。相框连上 Wi-Fi 后每约一分钟检查更新。屏幕可显示最近新增的五项未完成待办和未完成总数。

## 部署

将本目录的 Python 文件与依赖文件放到服务器。若沿用自带的 systemd 服务文件，部署目录为 `/opt/paperframe-todo`，依赖安装在该目录的 `vendor` 下。

```sh
python3 -m pip install -r requirements.txt --target vendor
```

把 Noto Serif SC 可变字体放在服务可读的目录，可使用[固件构建脚本](../firmware/README.md)获取的字体。配置文件 `/etc/paperframe-todo/config.json` 由 root 保管，权限为 `0600`。真实同步使用 `client_id`、`token_cache`、`list_id`、`font` 和 `device_token`。相框密钥须为 32 至 96 个 URL 安全字符，令牌缓存可放在 `/var/lib/paperframe-todo/`。

用 Microsoft 应用注册的客户端 ID 配置服务。在服务账号下运行 `todo_service.py authorize --config <配置路径>`，完成微软设备登录并授权 `Tasks.Read`。再以 `lists` 子命令查找清单 ID。授权和同步服务应使用同一状态目录，授权期间暂停同步服务以免并行写入令牌缓存。

服务默认监听 `127.0.0.1:18085`。通过自己的 HTTPS 反向代理提供 `GET /frame`，在小程序的 Microsoft To Do 设置中填入 HTTPS 地址和相框密钥。相框在帧变化并且 CRC32 校验通过后才替换缓存。断网期间继续显示上次结果。

## 本地预览

`todo_card.py` 可用 Graph 任务 JSON 数组生成预览和原始帧。

```sh
python3 todo_card.py tasks.json --font /path/to/NotoSerifSC.ttf --preview preview.png --frame frame.bin
```
