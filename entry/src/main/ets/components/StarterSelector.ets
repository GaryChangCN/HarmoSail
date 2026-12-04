import { AppPalette, makePalette } from '../theme/Appearance';
import { LengthMetrics } from '@kit.ArkUI';
import { BusinessError } from '@kit.BasicServicesKit';
import { fileIo, hash, picker } from '@kit.CoreFileKit';
import { taskpool, util } from '@kit.ArkTS';
import { bundledDiskName, hasBundledDesktop, prepareBundledDesktop } from '../storage/DesktopStarter';
import guest from 'libharmosail.so';

@Concurrent
function decompress(sourceFd: number, outputFd: number): void {
  guest.decompressStarter(sourceFd, outputFd);
}

PersistentStorage.persistProp<string>('umlBootDisk', '');
let checkedPendingImports: boolean = false;

function readAt(fd: number, offset: number, size: number): DataView {
  const bytes = new ArrayBuffer(size);
  fileIo.lseek(fd, offset, fileIo.WhenceType.SEEK_SET);
  if (fileIo.readSync(fd, bytes) !== size) {
    throw new Error('镜像数据不完整');
  }
  return new DataView(bytes);
}

function lba(view: DataView, offset: number): number {
  return view.getUint32(offset, true) + view.getUint32(offset + 4, true) * 4294967296;
}

function verifyStarter(fd: number, erofs: boolean): void {
  const size = fileIo.statSync(fd).size;
  if (erofs) {
    if (size < 4096 || size % 512 !== 0 || readAt(fd, 1024, 4).getUint32(0, true) !== 0xe0f5e1e2) {
      throw new Error('EROFS 超级块无效');
    }
    return;
  }
  const header = readAt(fd, 512, 92);
  if (size % 512 !== 0 || header.getUint32(0) !== 0x45464920 || header.getUint32(4) !== 0x50415254) {
    throw new Error('需要使用 512 字节扇区的原始 GPT 镜像');
  }
  const table = lba(header, 72) * 512;
  if (table < 1024 || table + 128 > size || header.getUint32(84, true) < 128) {
    throw new Error('GPT 分区表超出镜像范围');
  }
  const part = readAt(fd, table, 128);
  const start = lba(part, 32) * 512;
  const end = (lba(part, 40) + 1) * 512;
  if (start <= table || start + 2048 > end || end > size ||
    readAt(fd, start + 1024 + 56, 2).getUint16(0, true) !== 0xef53) {
    throw new Error('第一分区需要包含 ext4 根文件系统');
  }
}

function label(name: string): string {
  return name.length > 0 ? name.slice('harmosail-vm-'.length + 36 + 1).replace(/\.(img|erofs|android)$/, '') : 'Alpine';
}

@Component
export struct StarterSelector {
  @StorageLink('appPalette') palette: AppPalette = makePalette('green', true);
  @Prop bootDisk: string = '';
  @Prop beforeBoot: boolean = false;
  @Prop filesDir: string;
  @StorageLink('umlBootDisk') nextDisk: string = '';
  @State choices: string[] = [];
  @State message: string = '';
  @State importing: boolean = false;

  aboutToAppear(): void {
    try {
      const names = fileIo.listFileSync(this.filesDir);
      this.choices = names.filter((s: string) => (!s.endsWith('.android') || guest.hasAndroidLinux()) && /^harmosail-vm-[a-zA-Z0-9_.-]+\.(img|erofs|android)$/.test(s));
      // An application killed during decompression cannot run the finally
      // block. Only clear unpublished files on the first view in this process.
      if (!checkedPendingImports) {
        checkedPendingImports = true;
        names.filter((s: string) => /^harmosail-vm-[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}-[a-zA-Z0-9_.-]+\.(img|erofs|android)\.part$/.test(s))
          .forEach((s: string) => fileIo.unlinkSync(this.filesDir + '/' + s));
      }
    } catch (error) {
      this.message = '读取启动盘列表失败，' + (error as Error).message;
    }
  }

  private async importDisk(kind: string): Promise<void> {
    if (this.importing) return;
    this.importing = true;
    this.message = '';
    let temporary = '';
    try {
      const dialog = new picker.DocumentViewPicker(this.getUIContext().getHostContext()!);
      const android = kind === 'android';
      const filter = android ? 'Android 系统盘|.img,.zst' :
        (kind === 'erofs' ? 'EROFS 系统镜像|.erofs,.zst' : 'GPT 磁盘镜像|.img,.zst');
      const files = await dialog.select({ maxSelectNumber: 1, fileSuffixFilters: [filter] });
      if (files.length === 0) return;
      const filename = decodeURIComponent(files[0].split('/').pop() ?? 'Linux.img');
      const compressed = /\.zst$/i.test(filename);
      const unpacked = filename.replace(/\.zst$/i, '');
      const erofs = /\.erofs$/i.test(unpacked);
      const stem = unpacked.replace(/\.(img|erofs|android)$/i, '')
        .replace(/[^A-Za-z0-9_.-]+/g, '-').slice(0, 75);
      const name = 'harmosail-vm-' + util.generateRandomUUID() + '-' + (stem || 'Linux') + (android ? '.android' : (erofs ? '.erofs' : '.img'));
      temporary = this.filesDir + '/' + name + '.part';
      const source = await fileIo.open(files[0], fileIo.OpenMode.READ_ONLY);
      try {
        if (compressed) {
          this.message = '正在解压磁盘镜像';
          const destination = await fileIo.open(temporary, fileIo.OpenMode.CREATE | fileIo.OpenMode.WRITE_ONLY);
          try {
            await taskpool.execute(decompress, source.fd, destination.fd);
          } finally {
            await fileIo.close(destination);
          }
        } else {
          if (!android) verifyStarter(source.fd, erofs);
          this.message = '正在复制磁盘镜像';
          fileIo.lseek(source.fd, 0, fileIo.WhenceType.SEEK_SET);
          await fileIo.copyFile(source.fd, temporary);
        }
      } finally {
        await fileIo.close(source);
      }
      const copy = await fileIo.open(temporary, fileIo.OpenMode.READ_WRITE);
      try {
        if (android) {
          this.message = '正在校验 Android 系统盘';
          const digest = await hash.hash(temporary, 'sha256');
          if (digest.toLowerCase() !== '0f2e14ed443981f10bd57eb3c9798f9268e87259e6fb14d4477f318eabca7e1a') {
            throw new Error('需要 Kernarium 20261121-los24-r29 的原版 system.img');
          }
        } else {
          verifyStarter(copy.fd, erofs);
        }
        await fileIo.fsync(copy.fd);
      } finally {
        await fileIo.close(copy);
      }
      await fileIo.rename(temporary, this.filesDir + '/' + name);
      temporary = '';
      this.choices = [...this.choices, name];
      this.nextDisk = name;
      this.message = '重新打开 HarmoSail 后启动 ' + label(name);
    } catch (error) {
      const message = (error as BusinessError).code === 13900025 ?
        '手机存储空间不足，请释放空间后重新导入' : (error as Error).message;
      this.message = '导入失败，' + message;
    } finally {
      this.importing = false;
      try {
        if (temporary && fileIo.accessSync(temporary)) await fileIo.unlink(temporary);
      } catch (error) {
        this.message += '；临时文件清理失败，' + (error as Error).message;
      }
    }
  }

  private async selectBundled(): Promise<void> {
    this.importing = true;
    this.message = '正在准备 Debian 桌面';
    try {
      const name = await prepareBundledDesktop(this.getUIContext().getHostContext()!, this.nextDisk, true);
      if (!this.choices.includes(name)) this.choices = [...this.choices, name];
      this.nextDisk = name;
      this.message = '重新打开 HarmoSail 后使用 Debian 桌面';
    } catch (error) {
      this.message = (error as Error).message;
    } finally {
      this.importing = false;
    }
  }

  private menu(): MenuElement[] {
    const items: MenuElement[] = [{ value: '下次启动 Alpine', action: () => { this.nextDisk = ''; this.message = ''; } }];
    for (const name of this.choices) {
      items.push({ value: '下次启动 ' + label(name), action: () => { this.nextDisk = name; this.message = ''; } });
    }
    if (hasBundledDesktop(this.getUIContext().getHostContext()!) &&
      !this.choices.includes(bundledDiskName(this.getUIContext().getHostContext()!))) {
      items.push({ value: '使用随包 Debian 桌面', action: () => { this.selectBundled(); } });
    }
    items.push({ value: '导入 GPT 磁盘镜像', action: () => { this.importDisk('gpt'); } });
    items.push({ value: '导入 EROFS 系统镜像', action: () => { this.importDisk('erofs'); } });
    if (guest.hasAndroidLinux()) {
      items.push({ value: '导入 Android 系统盘', action: () => { this.importDisk('android'); } });
    }
    return items;
  }

  private restart(): void {
    try {
      const context = this.getUIContext().getHostContext()!;
      context.getApplicationContext().restartApp({ bundleName: context.applicationInfo.name,
        abilityName: 'EntryAbility' });
    } catch (error) {
      this.message = '重启失败，' + (error as Error).message;
    }
  }

  build() {
    Flex({ wrap: FlexWrap.Wrap, space: { main: LengthMetrics.vp(6), cross: LengthMetrics.vp(6) } }) {
      Button('启动盘 · ' + label(this.nextDisk)).id('uml-starter').fontSize(14).height(42).borderRadius(9).backgroundColor(this.palette.raised).fontColor(this.palette.foreground)
        .enabled(!this.importing).bindMenu(this.menu())
      if (this.beforeBoot || this.nextDisk !== this.bootDisk) {
        Button(this.beforeBoot ? '启动所选系统' : '重启并切换').id('uml-restart-system').fontSize(14).height(42).borderRadius(9).backgroundColor(this.palette.accent).fontColor(this.palette.onAccent)
          .enabled(!this.importing).onClick(() => this.restart())
      }
      if (this.message) {
        Text(this.message).fontSize(13).fontColor(this.palette.secondary).width('100%')
      }
    }.width('100%')
  }
}
