// SPDX-License-Identifier: GPL-2.0-only
import { picker } from '@kit.CoreFileKit';
import { TerminalSessions } from '../input/TerminalSessions';
import { HomeArchive, byteLabel } from '../storage/HomeArchive';
import { HomeReply, HomeRow, HomeRule, collapseHome, insertHomePage, selectionState, toggleSelection } from '../storage/HomeTree';
import { AppPalette, makePalette } from '../theme/Appearance';

@Component
export struct HomeExportPanel {
  @StorageLink('appPalette') palette: AppPalette = makePalette('blue', true);
  sessions: TerminalSessions | undefined = undefined;
  @State private rows: HomeRow[] = [];
  @State private rules: HomeRule[] = [];
  @State private hidden: boolean = false;
  @State private reading: boolean = false;
  @State private exporting: boolean = false;
  @State private saving: boolean = false;
  @State private message: string = '';
  private archive?: HomeArchive;
  private request: number = 0;
  private timer: number = -1;
  private attached: boolean = false;

  aboutToAppear(): void {
    this.attached = true;
    this.load(-1);
  }

  aboutToDisappear(): void {
    this.attached = false;
    clearTimeout(this.timer);
    if (this.sessions) this.sessions.onHome = () => {};
    this.archive?.cancel();
  }

  private load(index: number): void {
    if (!this.sessions || this.reading || this.exporting) return;
    const path = index < 0 ? '' : this.rows[index].path;
    const after = index < 0 ? '' : this.rows[index].after ?? '';
    this.message = '';
    if (index >= 0 && this.rows[index].expanded) {
      this.rows = collapseHome(this.rows, index);
      return;
    }
    this.request = this.sessions.nextHomeId();
    this.reading = true;
    this.sessions.onHome = (reply: HomeReply) => {
      if (!this.reading || reply.token !== this.request) return;
      clearTimeout(this.timer);
      this.reading = false;
      if (reply.action !== 'list' || !reply.entries) {
        this.message = '无法打开目录，请检查权限或刷新列表。';
        return;
      }
      this.rows = insertHomePage(this.rows, index, path, reply.entries, reply.after ?? '');
      if (!this.rows.length) this.message = '用户目录下没有可显示的文件。';
    };
    if (!this.sessions.sendHome({ action: 'list', token: this.request, path: path, after: after, hidden: this.hidden })) {
      this.reading = false;
      this.message = '暂时无法读取目录，请稍后重试。';
      return;
    }
    this.timer = setTimeout(() => {
      this.reading = false;
      this.message = '读取目录超时，请刷新重试。';
    }, 20000);
  }

  private reset(hidden: boolean): void {
    this.hidden = hidden;
    this.rules = [];
    this.rows = [];
    this.load(-1);
  }

  private reload(hidden: boolean): void {
    if (!this.rules.length) {
      this.reset(hidden);
      return;
    }
    this.getUIContext().showAlertDialog({
      title: '重新读取用户目录？', message: '这会清空当前勾选。手机和 Debian 中的文件不会改变。',
      primaryButton: { value: '取消', action: () => {} },
      secondaryButton: { value: '重新读取', action: () => { this.reset(hidden); } }
    });
  }

  private async choose(): Promise<string> {
    const dialog = new picker.DocumentViewPicker(this.getUIContext().getHostContext()!);
    const options = new picker.DocumentSaveOptions();
    options.newFileNames = ['HarmoSail-home-' + new Date().toISOString().slice(0, 19).replace(/:/g, '-') + '.zip'];
    const files = await dialog.save(options);
    return files?.[0] ?? '';
  }

  private exportFiles(): void {
    const sessions = this.sessions;
    if (!sessions || !this.attached || this.reading || this.exporting || !this.rules.length) return;
    const id = sessions.nextHomeId();
    this.exporting = true;
    this.archive = new HomeArchive(this.getUIContext().getHostContext()!.cacheDir, id,
      request => sessions.sendHome(request), () => this.choose(), (message: string, done: boolean) => {
        if (!this.attached) return;
        this.message = message;
        this.saving = !done && this.archive?.saving === true;
        if (done) {
          this.exporting = false;
          this.archive = undefined;
        }
      });
    sessions.onHome = (reply: HomeReply) => { this.archive?.receive(reply); };
    this.archive.start(this.rules, this.hidden);
  }

  private confirm(): void {
    const selected = this.rules.filter((r: HomeRule) => r.checked).map((r: HomeRule) => r.path);
    const preview = selected.slice(0, 4).join('\n') + (selected.length > 4 ? '\n…' : '');
    const exclusions = this.rules.length - selected.length;
    this.getUIContext().showAlertDialog({
      title: '将所选内容导出为 ZIP？',
      message: preview + (exclusions ? '\n另有 ' + exclusions + ' 项已排除。' : '') +
        '\n\n保留相对用户目录的路径。' + (this.hidden ? '包含隐藏项，请特别检查密钥和配置。' : '跳过隐藏项。') +
        '压缩包未加密，请确认没有敏感信息，并在系统文件选择器中选择安全位置。',
      primaryButton: { value: '取消', action: () => {} },
      secondaryButton: { value: '开始导出', action: () => { this.exportFiles(); } }
    });
  }

  @Builder
  entryRow(row: HomeRow, index: number) {
    Row({ space: 6 }) {
      if (row.after !== undefined) {
        Button(row.title).fontSize(13).fontColor(this.palette.accent).backgroundColor(Color.Transparent)
          .enabled(!!row.after && !this.reading && !this.exporting).onClick(() => { this.load(index); })
      } else {
        Button({ type: ButtonType.Normal }) {
          Row({ space: 8 }) {
            Text(row.directory ? (row.expanded ? '▾' : '▸') : '·').fontSize(22)
              .width(18).fontColor(this.palette.accent).accessibilityLevel('no')
            Column({ space: 2 }) {
              Text(row.title).fontSize(15).fontColor(this.palette.foreground).width('100%')
                .wordBreak(WordBreak.BREAK_ALL)
              Text(row.directory ? '目录' : byteLabel(row.size)).fontSize(12).fontColor(this.palette.muted).width('100%')
            }.layoutWeight(1)
          }.width('100%').padding({ top: 9, bottom: 9 })
        }.layoutWeight(1).padding(0).backgroundColor(Color.Transparent)
          .accessibilityText((row.directory ? (row.expanded ? '折叠 ' : '展开 ') : '选择 ') + row.path)
          .enabled(!this.reading && !this.exporting)
          .onClick(() => {
            if (row.directory) this.load(index);
            else this.rules = toggleSelection(this.rules, row.path);
          })
        Button({ type: ButtonType.Normal }) {
          Text(selectionState(this.rules, row.path) === 'partial' ? '−' :
            (selectionState(this.rules, row.path) === 'checked' ? '✓' : ''))
            .fontSize(17).fontWeight(FontWeight.Bold).textAlign(TextAlign.Center)
            .width(23).height(23).borderRadius(6).fontColor(this.palette.onAccent)
            .border({ width: 1, color: this.palette.accent })
            .backgroundColor(selectionState(this.rules, row.path) === 'empty' ? Color.Transparent : this.palette.accent)
        }.width(44).height(48).padding(0).backgroundColor(Color.Transparent)
          .accessibilityText((selectionState(this.rules, row.path) === 'partial' ? '部分已选，' :
            (selectionState(this.rules, row.path) === 'checked' ? '已选，' : '未选，')) + row.path)
          .accessibilitySelected(selectionState(this.rules, row.path) === 'checked')
          .enabled(!this.reading && !this.exporting)
          .onClick(() => { this.rules = toggleSelection(this.rules, row.path); })
      }
    }.padding({ left: Math.min(80, row.depth * 16) }).width('100%')
  }

  build() {
    Column({ space: 9 }) {
      Text('本机 Debian · 用户目录（~）').fontSize(16).fontWeight(FontWeight.Medium)
        .width('100%').fontColor(this.palette.foreground)
      Text('点目录名展开，勾选目录包含其子项。可单独取消子项。跳过符号链接、特殊文件及不支持的文件名。')
        .width('100%').fontSize(13).lineHeight(19).fontColor(this.palette.secondary)
      Row({ space: 8 }) {
        Button(this.hidden ? '隐藏并排除隐藏项' : '显示并包含隐藏项').id('export-hidden')
          .height(36).fontSize(13).borderRadius(9).backgroundColor(this.palette.raised)
          .fontColor(this.hidden ? this.palette.warning : this.palette.foreground)
          .enabled(!this.reading && !this.exporting).onClick(() => { this.reload(!this.hidden); })
        Blank()
        Button('刷新').id('export-refresh').height(36).fontSize(13).borderRadius(9)
          .backgroundColor(this.palette.raised).fontColor(this.palette.foreground)
          .enabled(!this.reading && !this.exporting).onClick(() => { this.reload(this.hidden); })
      }.width('100%')
      if (this.hidden) {
        Text('已包含隐藏项，请留意 .ssh 等目录中的敏感文件。').fontSize(13).fontColor(this.palette.warning).width('100%')
      }
      List() {
        ForEach(this.rows, (row: HomeRow, index: number) => {
          ListItem() { this.entryRow(row, index) }
        }, (row: HomeRow, index: number) =>
          JSON.stringify([index, row.path, row.after, row.expanded, row.size]))
      }.id('export-tree').width('100%').layoutWeight(1).divider({ strokeWidth: 1, color: this.palette.border })
      if (this.reading || this.message) {
        Text(this.reading ? '正在读取目录…' : this.message).id('export-status').fontSize(14)
          .fontColor(this.palette.secondary).width('100%')
      }
      if (this.exporting) {
        Button(this.saving ? '正在保存…' : '取消导出').id('export-cancel').width('100%').height(44).borderRadius(10)
          .fontColor(this.palette.foreground).backgroundColor(this.palette.raised)
          .enabled(!this.saving).onClick(() => { this.archive?.cancel(); })
      } else {
        Row({ space: 10 }) {
          Button('清空勾选').id('export-clear').height(44).fontSize(14).borderRadius(10)
            .backgroundColor(this.palette.raised).fontColor(this.palette.foreground).enabled(!!this.rules.length)
            .onClick(() => { this.rules = []; })
          Button(this.rules.length ? '导出 ZIP（' + this.rules.filter((r: HomeRule) => r.checked).length + '）' :
            '导出 ZIP').id('export-start').height(44).layoutWeight(1).borderRadius(10)
            .backgroundColor(this.palette.accent).fontColor(this.palette.onAccent)
            .enabled(!this.reading && !!this.rules.length).onClick(() => { this.confirm(); })
        }.width('100%')
      }
    }.width('100%').layoutWeight(1).padding({ left: 18, right: 18, top: 12, bottom: 20 })
  }
}
