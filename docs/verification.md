# 验收说明

这里记录可复用的操作步骤和预期结果。原始日志、设备标识、逐轮计时和截图保存在忽略的 `.work/`；长期维护记录放在 `.local/notes/`。公开 CI 仅发布检查状态，详细构建与运行记录通过接收证书加密交付。

## 宿主回归

```sh
python3 scripts/prepare-image.py
cmake -S . -B .work/host -DCMAKE_BUILD_TYPE=Release
cmake --build .work/host --parallel
ctest --test-dir .work/host --output-on-failure
```

`host.yml` 检查运行时、磁盘导入、终端、鼠标和键盘逻辑。`aot-differential.yml` 在 ARM64 runner 对照原生结果、解释器、基本块和签名代码，检查访存、原子、页权限、故障及重试。云端通过不代表设备渲染、签名与输入已经通过。

## 云端内核与镜像

按[构建指南](build.md)运行 `arm64-uml.yml`。不指定手机构建时，编译内核并运行 UML 启动与来宾检查。启用 `phone_hap` 和 `debian_aot` 后，从干净源码生成内核、Debian、匹配的 AOT 和未签名 HAP。`debian-starter.yml` 可单独构建根盘，检查 GPT、校验和、必需软件包清单。下载密文后在本机解密并核对清单。

## 手机安装与数据

在授权的目标设备上操作，HDC 命令显式指定 `-t "$TARGET"`。测试前保存现有任务和磁盘；覆盖升级沿用应用标识与签名。干净安装与保留用户数据的升级分别验收。

1. 安装签名 HAP，进入终端，执行 `uname -a`、`cat /etc/os-release`、`node --version`、`npm --version`、`dsh --version`。
2. 用 `printf 'persistent\n' > ~/harmosail-check.txt; sync` 写入文件，正常关闭并重开，读回同一文件。
3. 检查可写层默认容量及资源设置的扩容。扩容前后核对文件，容量只增不减。
4. 切换终端和桌面后，检查同一个后台进程仍存在。结束应用后只承诺磁盘持久化，不要求恢复被终止的 shell。

## 终端与桌面

- 侧边入口新建两个终端，分别设置不同变量，重命名、切换、关闭，检查独立 PTY 与共享文件。
- 输出 `printf '\033[31;1mred\033[0m normal\n'` 和 `ls --color=always`，检查颜色、粗体及重置。检查中文宽字符、回车刷新、历史滚动与纯文本复制。
- 首次进入终端时不启动图形环境；点击桌面后出现 Linux 壁纸、任务栏和 Files。打开 Mousepad，检查窗口拖动、最大化、还原、边缘缩放和关闭。
- 分别用直接触摸与鼠标模式检查点击、拖动、右键。真实输入法验收才使用手机键盘路径，检查中文候选、提交及 Ctrl、Tab、方向键。
- 在折叠设备内外屏切换，检查来宾输出分辨率、触点与指针、最大化窗口以及同一桌面进程。键盘弹出和收起不应触发分辨率更改。不要求半开姿态。

## 网络与后台

在 Debian 中运行 `curl -fsS https://example.com`，检查实际响应。在测试目录运行 `python3 -m http.server 8080 --bind 10.0.2.15`，用手机浏览器访问 `http://127.0.0.1:8080`。Harness 使用[桌面与浏览器指南](mobile-desktop.md)中的命令，临时认证 token 不进入公开截图或日志。

分别检查普通切后台、最近任务锁定、系统小窗及返回前台。记录来宾是否持续推进、服务能否访问和会话是否保留。系统可能冻结或结束进程；不能把多任务锁定等同于无限后台授权。

## 性能对照

保持设备或 runner、根盘初态、Node/npm/依赖版本、vCPU、内存和 AOT 条件一致，交错运行对照与候选。使用原版 npm 的离线安装和原版 `nrm -h`，以完整命令的墙钟时间及退出结果判断收益。采样与计时分开；区分未匹配 AOT、已命中后回退、CPU 执行及 I/O 等待。私有结果留在本地。云端 Linux、鸿蒙 ABI 编译与真机结果分别报告，不互相替代。
