// SPDX-License-Identifier: GPL-2.0-only
import { pasteboard } from '@kit.BasicServicesKit';
import { bundleManager } from '@kit.AbilityKit';
import { diagnosticText, crashExcerpt } from '../input/DiagnosticText';
import { FaultLogger } from '@kit.PerformanceAnalysisKit';
import { AppPalette, makePalette } from '../theme/Appearance';

export async function copyLocalText(text: string): Promise<void> {
  const data = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text);
  const properties = data.getProperty();
  properties.shareOption = pasteboard.ShareOption.LOCALDEVICE;
  data.setProperty(properties);
  await pasteboard.getSystemPasteboard().setData(data);
}

@Component
export struct DiagnosticPanel {
  @StorageLink('appPalette') palette: AppPalette = makePalette('blue', true);
  @Prop status: string;
  @Prop logs: string;
  @State private version: string = '（正在读取版本）';
  @State private expanded: boolean = false;
  @State private copying: boolean = false;
  @State private reading: boolean = false;
  @State private crash: string = '';
  private reason: number = AppStorage.get<number>('lastExitReason') ?? -1;

  aboutToAppear(): void {
    bundleManager.getBundleInfoForSelf(bundleManager.BundleFlag.GET_BUNDLE_INFO_DEFAULT)
      .then((info: bundleManager.BundleInfo) => {
        this.version = info.versionName ? info.versionName + ' (' + info.versionCode + ')' : '（版本未知）';
      })
      .catch(() => { this.version = '（版本未知）'; });
  }

  private async copy(all: boolean): Promise<void> {
    if (this.copying) return;
    this.copying = true;
    let message = all ? '已复制诊断和全部日志' : '已复制诊断';
    try {
      const text = diagnosticText(this.version, this.status, this.reason, this.crash, all ? this.logs : undefined);
      await copyLocalText(text);
    } catch (_) {
      message = '复制失败，请长按文字选择复制';
    } finally {
      this.copying = false;
    }
    this.getUIContext().getPromptAction().showToast({ message: message });
  }

  // Read only on demand. Do not register a persistent system event watcher.
  private async readCrash(): Promise<void> {
    if (this.reading) return;
    this.reading = true;
    try {
      const list = await FaultLogger.query(FaultLogger.FaultType.CPP_CRASH);
      if (!list || list.length === 0) {
        this.crash = '系统暂无本应用的原生崩溃摘要';
        return;
      }
      const last = list.sort((a: FaultLogger.FaultLogInfo, b: FaultLogger.FaultLogInfo) =>
        b.timestamp - a.timestamp)[0];
      this.crash = crashExcerpt(last.reason, last.summary || '', last.timestamp);
    } catch (_) {
      this.crash = '系统未提供崩溃摘要，仍可复制诊断和启动日志';
    } finally {
      this.reading = false;
    }
  }

  build() {
    Column({ space: 12 }) {
      Text(diagnosticText(this.version, this.status, this.reason, this.crash)).id('diagnostics-summary')
        .fontSize(15).lineHeight(24).fontColor(this.palette.foreground).width('100%')
        .copyOption(CopyOptions.LocalDevice)
      Row({ space: 10 }) {
        Button('复制诊断').id('copy-diagnostics').height(44).layoutWeight(1).borderRadius(10)
          .fontSize(15).backgroundColor(this.palette.raised).fontColor(this.palette.foreground)
          .enabled(!this.copying && !this.reading).onClick(() => { this.copy(false); })
        Button('复制全部日志').id('copy-all-logs').height(44).layoutWeight(1).borderRadius(10)
          .fontSize(15).backgroundColor(this.palette.accent).fontColor(this.palette.onAccent)
          .enabled(!this.copying && !this.reading).onClick(() => { this.copy(true); })
      }.width('100%')
      Text('全部日志包含上方诊断和本次保留的启动日志。只复制到本机剪贴板，分享前请检查路径、地址和个人信息。')
        .fontSize(14).lineHeight(22).fontColor(this.palette.secondary).width('100%')
      Button(this.reading ? '正在读取…' : '读取本应用崩溃摘要').id('read-crash-summary')
        .width('100%').height(42).borderRadius(9).fontSize(14)
        .fontColor(this.palette.foreground).backgroundColor(this.palette.raised)
        .enabled(!this.reading && !this.copying).onClick(() => { this.readCrash(); })
      Button(this.expanded ? '收起启动日志' : '查看启动日志').id('settings-boot-log')
        .width('100%').height(42).borderRadius(9).fontSize(14)
        .fontColor(this.palette.foreground).backgroundColor(this.palette.raised)
        .onClick(() => { this.expanded = !this.expanded; })
      if (this.expanded) {
        Text(this.logs || '暂无启动日志').id('uml-boot-log').fontFamily('monospace').fontSize(12).lineHeight(18)
          .fontColor(this.palette.secondary).copyOption(CopyOptions.LocalDevice).width('100%')
      }
    }.width('100%')
  }
}
