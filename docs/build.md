# Build and run / 构建与真机运行

The default `main` branch contains the complete source. Fork the repository and enable GitHub Actions. Native Linux, graphics and app builds run on `ubuntu-24.04-arm`; device signing stays on your own computer. The app bundle is `org.harmosail.linux`.

默认 `main` 分支包含完整源码。fork 后启用 GitHub Actions，原生构建在 ARM64 runner 运行，本机负责签名和安装。完整 HAP 内置 Debian 与按需启动的桌面，无需手动导入磁盘。

## Receive encrypted artifacts / 接收加密工件

Install GitHub CLI and OpenSSL. Create a local recipient key, separate from HarmonyOS signing credentials. Only the public certificate goes to GitHub:

```sh
mkdir -p .local/transfer .work/cloud
(umask 077 && openssl req -x509 -newkey rsa:3072 -nodes -days 365 \
  -subj /CN=HarmoSail-local-build -keyout .local/transfer/key.pem \
  -out .local/transfer/cert.pem)
recipient=$(openssl x509 -in .local/transfer/cert.pem -outform DER | openssl base64 -A)
gh variable set HARMOSAIL_BUILD_RECIPIENT --body "$recipient"
```

`recipient_certificate` can override the repository variable for a manual build. Build logs, SDKs, root disks and HAPs are encrypted for that recipient and retained for one day. Keep the private key locally. Read [redistribution conditions](third-party.md) before distributing combined binaries.

公开 CI 只展示检查状态，详细日志和构建产物加密交付。接收私钥与鸿蒙签名材料均留在本机。没有配置接收证书时仍可运行源码与内核检查，但不能取回详细记录；完整 HAP 构建需要接收证书。

## Kernel and guest tests / 内核与来宾检查

```sh
gh workflow run arm64-uml.yml --ref main
gh run list --workflow arm64-uml.yml --limit 5
```

The workflow checks out pinned Linux, Kernarium and userspace-engine sources, builds Virgl and UML, and runs guest regressions. Set `RUN_ID` to your completed run:

```sh
gh run download "$RUN_ID" -n harmosail-sdk-sealed -D .work/cloud
openssl cms -decrypt -binary -inform DER -in .work/cloud/uml-sdk.cms \
  -recip .local/transfer/cert.pem -inkey .local/transfer/key.pem -out .work/cloud/sdk.tar.gz
mkdir -p .work/cloud/sdk
tar -xzf .work/cloud/sdk.tar.gz -C .work/cloud/sdk
(cd .work/cloud/sdk && shasum -a 256 -c SHA256SUMS)
```

## Full unsigned HAP / 完整未签名应用

Obtain Linux ARM64 Command Line Tools **26.0.0.865** from Huawei Developer. Store its valid download URL in the Actions secret `HARMOSAIL_PERF_CLI_URL`, using GitHub's secret input or `gh secret set` through standard input. The workflow verifies SHA-256 `1a37d1f867ca47da49df947850d2f0fdaf696bc5b0c277e35249577159a47aed`. Download URLs may expire; update the secret when necessary. The toolchain is not redistributed or cached by this workflow.

从华为开发者官网取得上述工具链的有效下载地址，仅保存到 Actions secret。过期后需更新。运行以下构建会从源码生成内核、鸿蒙图形与网络库、干净 Debian、完整 Kernarium 用户态执行器及未签名 HAP（不含混合后端与 AOT）：

```sh
gh workflow run arm64-uml.yml --ref main -f phone_hap=true
# Set RUN_ID to this completed run.
mkdir -p .work/phone-hap
gh run download "$RUN_ID" -n harmosail-unsigned-hap-sealed -D .work/phone-hap
openssl cms -decrypt -binary -inform DER -in .work/phone-hap/phone-hap.cms \
  -recip .local/transfer/cert.pem -inkey .local/transfer/key.pem \
  -out .work/phone-hap/HarmoSail-unsigned.hap
```

Use DevEco's `hap-sign-tool.jar sign-app` locally with your own certificate and a profile authorizing your device. Never commit signing configuration. If using DevEco's automatic signing, move the generated `app.signingConfigs` array to ignored `.local/debug-signing.json` and restore the project array to `[]`. [Huawei signing guide](https://developer.huawei.com/consumer/en/doc/harmonyos-guides/ide-signing-auto/)

```sh
hdc list targets
hdc -t "$TARGET" install -r .work/phone-hap/HarmoSail-signed.hap
hdc -t "$TARGET" shell aa start -b org.harmosail.linux -a EntryAbility
```

Set `TARGET` to your own device. An upgrade must retain bundle name and signing identity. The writable overlay starts at 2 GiB and can grow to 4/8 GiB. Total installation space also includes the HAP and extracted system. Preserve existing writable disks. The development HAP uses the complete Kernarium engine without AOT.

覆盖安装须保留包名与签名身份。可写层默认 2 GiB，可扩容到 4／8 GiB；安装总占用还包括 HAP 和只读系统。已有用户磁盘的升级方式见[桌面指南](mobile-desktop.md)。

## Standalone Debian disk / 独立 Debian 根盘

```sh
gh workflow run debian-starter.yml --ref main
# Set DISK_RUN_ID to this completed run.
mkdir -p .work/starter
gh run download "$DISK_RUN_ID" -n harmosail-starter-sealed -D .work/starter
openssl cms -decrypt -binary -inform DER -in .work/starter/starter.cms \
  -recip .local/transfer/cert.pem -inkey .local/transfer/key.pem -out .work/starter/disk.tar
tar -xf .work/starter/disk.tar -C .work/starter
(cd .work/starter && zstd -dk debian-13-plasma-wayland.img.zst && shasum -a 256 -c SHA256SUMS)
```

The legacy product filename is retained for compatibility; the image contains Weston and the Linux mobile desktop, not Plasma. This standalone disk is for development; the full HAP already includes its matching system.

## Other checks / 其他检查

- `host.yml`: runtime, disk, terminal and input regression tests; runs on pull requests with read-only permissions and no secrets.
- `aot-differential.yml`: ARM64 native-result comparison for interpreter, basic blocks, AOT and mixed dispatch.
- `linux-desktop-client.yml`: compile the GPU desktop against Debian ARM64.
- `pages.yml`: build the bilingual static site and deploy only from `main` using a restricted Pages environment.

See [verification procedures](verification.md). Cloud builds do not replace signed-device UI and GPU testing.
