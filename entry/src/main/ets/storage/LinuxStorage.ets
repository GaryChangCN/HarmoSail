// SPDX-License-Identifier: GPL-2.0-only
import { common } from '@kit.AbilityKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import { taskpool } from '@kit.ArkTS';
import guest from 'libharmosail.so';

export class VolumeState {
  slot: string = '.';
  capacity: number = 0;
  allocated: number = 0;
  projects: number = 0;
  attached: boolean = false;
  previous: number = -1;
  previousCapacity: number = 0;
  trial: number = -1;
  testing: boolean = false;
}

export function volumePath(root: string, volume: VolumeState): string {
  return volume.slot === '.' ? root : root + '/' + volume.slot;
}

export function volumeAction(root: string, disk: string, action: string): VolumeState {
  return JSON.parse(guest.terminalVolume(root, disk, action)) as VolumeState;
}

@Concurrent
function transfer(root: string, disk: string, action: string, fd: number): string {
  return guest.terminalVolume(root, disk, action, fd);
}

export async function backupVolume(context: common.Context, root: string, disk: string,
  restore: boolean): Promise<boolean> {
  const dialog = new picker.DocumentViewPicker(context);
  const files = restore ?
    await dialog.select({ maxSelectNumber: 1, fileSuffixFilters: ['鸿舟备份|.hsbackup'] }) :
    await dialog.save({ newFileNames: ['HarmoSail-' + Date.now().toString() + '.hsbackup'] });
  if (!files.length) return false;
  const file = await fileIo.open(files[0], restore ? fileIo.OpenMode.READ_ONLY : fileIo.OpenMode.WRITE_ONLY);
  try {
    await taskpool.execute(transfer, root, disk, restore ? 'import' : 'export', file.fd);
    return true;
  } finally {
    await fileIo.close(file);
  }
}
