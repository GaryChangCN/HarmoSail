import { common } from '@kit.AbilityKit';
import { fileIo, statfs, hash } from '@kit.CoreFileKit';
import { taskpool, util } from '@kit.ArkTS';
import { installedDesktop } from './InstalledDesktop';
import guest from 'libharmosail.so';

const directory = 'desktop';
const immutableResource = 'debian-13-plasma-wayland.erofs.zst';
const legacyBundledBaseName = 'harmosail-vm-e923a0c1-3670-4b6b-842b-799e386d5047-Debian-KDE.';
const bundledBaseName = 'harmosail-vm-7e71bfb0-1b52-4f3a-b0f3-6b81d56ae401-Debian-Mobile.';

export function isBundledDesktop(name: string): boolean {
  return name === bundledBaseName + 'img' || name === bundledBaseName + 'erofs' ||
    name === legacyBundledBaseName + 'img' || name === legacyBundledBaseName + 'erofs';
}

export function bundledDiskName(context: common.Context): string {
  const ext = context.resourceManager.getRawFileListSync(directory).includes(immutableResource) ? 'erofs' : 'img';
  return bundledBaseName + ext;
}
let pending: Promise<string> | undefined;
PersistentStorage.persistProp<boolean>('bundledDesktopPrepared', false);
PersistentStorage.persistProp<string>('desktopPreparation', '');

interface ImageManifest {
  sha256?: string;
  size: number;
  allocated: number;
  compressed: number;
}

@Concurrent
function unpack(source: number, destination: number, offset: number, length: number): number {
  return guest.decompressStarter(source, destination, offset, length);
}

export function hasBundledDesktop(context: common.Context): boolean {
  return context.resourceManager.getRawFileListSync('').includes(directory);
}

async function prepare(context: common.Context, selected: string, explicit: boolean): Promise<string> {
  const diskName = bundledDiskName(context);
  if (guest.terminalRunning()) return selected;
  const files = fileIo.listFileSync(context.filesDir);
  const previous = installedDesktop(files, selected, [bundledBaseName + 'img', bundledBaseName + 'erofs',
    legacyBundledBaseName + 'img', legacyBundledBaseName + 'erofs'],
    AppStorage.get<boolean>('bundledDesktopPrepared') === true, explicit);
  if (previous !== undefined) {
    if (previous.endsWith('.img') && !files.includes(previous))
      throw new Error('找不到原来的整盘镜像，已停止自动初始化。');
    return previous;
  }
  const manager = context.resourceManager;
  const bytes = await manager.getRawFileContent(directory + '/manifest.json');
  const manifest = JSON.parse(util.TextDecoder.create('UTF-8').decodeToString(bytes)) as ImageManifest;
  const resource = directory + '/' + (diskName.endsWith('.erofs') ? immutableResource : 'debian-13-plasma-wayland.img.zst');
  const final = context.filesDir + '/' + diskName;
  const stamp = final + '.sha256';
  const available = statfs.getFreeSizeSync(context.filesDir);
  const required = manifest.allocated + 1536 * 1048576;
  if (available < required) {
    throw new Error('首次准备 Debian 桌面需要约 ' + Math.ceil(required / 1048576) +
      ' MiB 可用空间，当前可用 ' + Math.floor(available / 1048576) + ' MiB。');
  }
  const temporary = context.filesDir + '/.harmosail-desktop-initializing';
  const started = Date.now();
  let allocated: number = 0;
  const input = await manager.getRawFd(resource);
  try {
    if (input.length !== manifest.compressed) throw new Error('随包镜像长度不符');
    const output = await fileIo.open(temporary, fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC | fileIo.OpenMode.READ_WRITE);
    try {
      allocated = await taskpool.execute(unpack, input.fd, output.fd, input.offset, input.length) as number;
      if (fileIo.statSync(output.fd).size !== manifest.size) throw new Error('Debian 磁盘不完整');
    } finally {
      await fileIo.close(output);
    }
    if (manifest.sha256 && (await hash.hash(temporary, 'sha256')).toLowerCase() !== manifest.sha256)
      throw new Error('Debian 镜像校验失败，原系统保持不变');
    if (fileIo.accessSync(final) || fileIo.accessSync(final + '.state.ext4') ||
      fileIo.accessSync(final + '.volumes')) throw new Error('发现已有磁盘，已停止初始化。');
    if (diskName.endsWith('.erofs')) await writeStamp(final + '.fresh', '1');
    await fileIo.rename(temporary, final);
    if (manifest.sha256) await writeStamp(stamp, manifest.sha256);
    AppStorage.set<string>('desktopPreparation', '首次展开 ' + ((Date.now() - started) / 1000).toFixed(1) +
      ' 秒，稀疏磁盘初始占用 ' + Math.ceil(allocated / 1048576) + ' MiB，逻辑容量 ' +
      (manifest.size / 1073741824).toFixed(1) + ' GiB');
  } finally {
    await manager.closeRawFd(resource);
    if (fileIo.accessSync(temporary)) await fileIo.unlink(temporary);
  }
  AppStorage.set<string>('umlBootDisk', diskName);
  AppStorage.set<boolean>('bundledDesktopPrepared', true);
  return diskName;
}

async function writeStamp(path: string, digest: string): Promise<void> {
  const file = await fileIo.open(path, fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC | fileIo.OpenMode.WRITE_ONLY);
  try {
    await fileIo.write(file.fd, digest + '\n');
    await fileIo.fsync(file.fd);
  } finally {
    await fileIo.close(file);
  }
}

export async function prepareBundledDesktop(context: common.Context, selected: string, explicit: boolean = false): Promise<string> {
  if (pending) return pending;
  pending = prepare(context, selected, explicit);
  try {
    return await pending;
  } finally {
    pending = undefined;
  }
}
