// SPDX-License-Identifier: GPL-2.0-only
import { fileIo, hash, statfs } from '@kit.CoreFileKit';
import { util } from '@kit.ArkTS';
import { HomeReply, HomeRequest, HomeRule } from './HomeTree';

const prefix = 'harmosail-home-';
// Preserve the same free space required to start the bundled Debian guest.
const reserve = 1536 * 1024 * 1024;

// Called once at boot. Never inspect or delete unrelated cache entries.
export function discardHomeArchives(cacheDir: string): void {
  try {
    for (const name of fileIo.listFileSync(cacheDir)) {
      if (/^harmosail-home-[0-9a-f-]{36}\.part$/i.test(name)) {
        try { fileIo.unlinkSync(cacheDir + '/' + name); } catch (_) {}
      }
    }
  } catch (_) {}
}

export function byteLabel(size: number): string {
  if (size < 1024) return size + ' B';
  if (size < 1048576) return (size / 1024).toFixed(1) + ' KiB';
  if (size < 1073741824) return (size / 1048576).toFixed(1) + ' MiB';
  return (size / 1073741824).toFixed(2) + ' GiB';
}

// Only a checked, complete ZIP can reach the system document picker. Serial
// frames may arrive faster than async writes, so one drain owns the descriptor.
export class HomeArchive {
  private readonly directory: string;
  private readonly path: string;
  private readonly token: number;
  private readonly send: (request: HomeRequest) => boolean;
  private readonly choose: () => Promise<string>;
  private readonly update: (message: string, done: boolean) => void;
  private readonly base64: util.Base64Helper = new util.Base64Helper();
  private file?: fileIo.File;
  private queue: HomeReply[] = [];
  private writing: boolean = false;
  private closed: boolean = false;
  private written: number = 0;
  private acknowledged: number = 0;
  private timer: number = -1;
  saving: boolean = false;

  constructor(cacheDir: string, token: number, send: (request: HomeRequest) => boolean,
    choose: () => Promise<string>, update: (message: string, done: boolean) => void) {
    this.directory = cacheDir;
    this.path = cacheDir + '/' + prefix + util.generateRandomUUID() + '.part';
    this.token = token;
    this.send = send;
    this.choose = choose;
    this.update = update;
  }

  start(rules: HomeRule[], hidden: boolean): void {
    try {
      if (statfs.getFreeSizeSync(this.directory) <= reserve) {
        this.finish('手机临时空间不足，请清理后重试。');
        return;
      }
      this.file = fileIo.openSync(this.path, fileIo.OpenMode.CREATE | fileIo.OpenMode.WRITE_ONLY);
      if (!this.send({ action: 'start', token: this.token, rules: rules, hidden: hidden })) {
        this.finish('无法启动导出，请确认终端可用或分批勾选。');
        return;
      }
      this.update('正在压缩，请保持此页打开…', false);
      this.watch();
    } catch (_) {
      this.finish('无法创建临时压缩包，请检查手机剩余空间。');
    }
  }

  receive(reply: HomeReply): void {
    if (this.closed || reply.token !== this.token || this.saving) return;
    this.watch();
    this.queue.push(reply);
    if (!this.writing) this.drain();
  }

  cancel(): void {
    if (this.closed) return;
    this.send({ action: 'cancel', token: this.token });
    this.finish('已取消导出。');
  }

  private watch(): void {
    clearTimeout(this.timer);
    this.timer = setTimeout(() => {
      this.send({ action: 'cancel', token: this.token });
      this.finish('导出超时，请检查 Linux 状态或分批导出。');
    }, 120000);
  }

  private finish(message: string): void {
    if (this.closed) return;
    this.closed = true;
    this.queue = [];
    clearTimeout(this.timer);
    if (!this.writing) this.cleanup();
    this.update(message, true);
  }

  private cleanup(): void {
    if (this.file) {
      try { fileIo.closeSync(this.file); } catch (_) {}
      this.file = undefined;
    }
    try { fileIo.unlinkSync(this.path); } catch (_) {}
  }

  private async drain(): Promise<void> {
    this.writing = true;
    try {
      while (!this.closed && this.queue.length) {
        const part = this.queue.shift()!;
        if (part.action === 'failed') {
          this.finish('有文件无法读取或在导出时发生变化，请刷新后重试。');
          return;
        }
        if (part.offset !== this.written || !this.file) throw new Error('Unexpected archive position');
        if (part.action === 'done') {
          clearTimeout(this.timer);
          await this.save(part, this.file);
          return;
        }
        if (part.action !== 'data' || !part.data) throw new Error('Missing archive data');
        const chunk = this.base64.decodeSync(part.data);
        let offset = 0;
        while (offset < chunk.length && !this.closed) {
          const count = await fileIo.write(this.file.fd, chunk.buffer.slice(chunk.byteOffset + offset,
            chunk.byteOffset + chunk.length));
          if (count <= 0) throw new Error('Short write');
          offset += count;
        }
        if (this.closed) return;
        this.written += chunk.length;
        if (this.written - this.acknowledged >= 49152) {
          if (statfs.getFreeSizeSync(this.directory) <= reserve) {
            this.send({ action: 'cancel', token: this.token });
            this.finish('手机可用空间不足，已停止导出。请清理空间后重试。');
            return;
          }
          this.acknowledged = this.written;
          if (!this.send({ action: 'ack', token: this.token, offset: this.written })) {
            throw new Error('Disconnected');
          }
          this.update('已接收 ' + byteLabel(this.written) + '，请保持此页打开。', false);
        }
      }
    } catch (_) {
      this.send({ action: 'cancel', token: this.token });
      this.finish(this.saving ? '保存失败，请选择有足够空间的新文件。' : '压缩包接收失败，请检查手机空间后重试。');
    } finally {
      this.writing = false;
      if (this.closed) this.cleanup();
    }
  }

  private async save(part: HomeReply, file: fileIo.File): Promise<void> {
    this.update('正在校验压缩包…', false);
    await fileIo.close(file);
    this.file = undefined;
    const digest = await hash.hash(this.path, 'sha256');
    if (this.closed) return;
    if (!this.written || digest.toLowerCase() !== part.digest) {
      this.finish('压缩包校验失败，未保存。请重试。');
      return;
    }
    if (statfs.getFreeSizeSync(this.directory) < reserve + this.written) {
      this.finish('保存 ZIP 还需要 ' + byteLabel(this.written) + '，请清理手机空间或分批导出。');
      return;
    }
    this.saving = true;
    this.update('请选择 ZIP 保存位置。', false);
    const uri = await this.choose();
    if (this.closed) return;
    if (!uri) {
      this.finish('已取消保存。');
      return;
    }
    const target = await fileIo.open(uri, fileIo.OpenMode.WRITE_ONLY);
    try {
      if (this.closed) return;
      if ((await fileIo.stat(target.fd)).size !== 0) {
        this.finish('目标文件已存在，请选择新的文件名。');
        return;
      }
      try {
        await fileIo.copyFile(this.path, target.fd);
        await fileIo.fsync(target.fd);
        if ((await fileIo.stat(target.fd)).size !== this.written) throw new Error('Incomplete copy');
      } catch (error) {
        try { await fileIo.truncate(target.fd, 0); } catch (_) {}
        throw error as Error;
      }
    } finally {
      await fileIo.close(target);
    }
    this.finish('已保存 ZIP（' + byteLabel(this.written) + '）。' +
      (part.skipped ? '已跳过链接、特殊文件或不支持的文件名。' : ''));
  }
}
