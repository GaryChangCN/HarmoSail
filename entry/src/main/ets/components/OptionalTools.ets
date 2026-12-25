// SPDX-License-Identifier: GPL-2.0-only
import { OptionalTool, optionalTools, installList } from '../input/OptionalTools';
import { TerminalSessions, ToolsState } from '../input/TerminalSessions';
import { AppPalette, makePalette } from '../theme/Appearance';

@Component
export struct OptionalTools {
  @StorageLink('appPalette') palette: AppPalette = makePalette('blue', true);
  sessions: TerminalSessions | undefined = undefined;
  openTerminal: () => void = () => {};
  @State private installed: string[] = [];
  @State private selected: string[] = [];
  @State private message: string = '';
  @State private available: boolean = false;
  @State private loading: boolean = false;
  private timeout: number = -1;

  aboutToAppear(): void {
    if (!this.sessions) return;
    this.sessions.onTools = (state: ToolsState) => {
      clearTimeout(this.timeout);
      this.loading = false;
      this.available = !state.busy && !state.message;
      this.installed = state.installed;
      this.selected = installList(this.selected, this.installed);
      this.message = state.message || (state.busy ? '已有安装终端正在运行，请完成后刷新。' :
        (this.installed.length === optionalTools.length ? '所有扩展工具均已安装。' : ''));
    };
    this.refresh();
  }

  aboutToDisappear(): void {
    clearTimeout(this.timeout);
    if (this.sessions) this.sessions.onTools = () => {};
  }

  private refresh(): void {
    this.loading = true;
    this.available = false;
    this.message = '正在读取本机 Debian 软件包状态…';
    this.timeout = setTimeout(() => {
      this.loading = false;
      this.message = '读取超时，请确认 Debian 正在运行并重试。';
    }, 20000);
    this.sessions?.requestTools();
  }

  private toggle(name: string): void {
    if (!this.available || this.installed.includes(name)) return;
    this.selected = this.selected.includes(name) ?
      this.selected.filter((item: string) => item !== name) : this.selected.concat([name]);
  }

  private confirm(): void {
    const names = installList(this.selected, this.installed);
    if (!this.available || !names.length) return;
    this.getUIContext().showAlertDialog({
      title: '在本机 Debian 安装 ' + names.length + ' 个工具？',
      message: names.join('、') + '\n\n将在新终端用 sudo 更新 APT 索引并安装所选软件及依赖。会使用网络和可写盘空间。请留意终端中的确认提示，安装期间不要关闭该终端。',
      primaryButton: { value: '取消', action: () => {} },
      secondaryButton: { value: '打开安装终端', action: () => {
        if (!this.sessions?.installTools(names)) {
          this.message = '终端尚未就绪或会话已满。请关闭不用的终端后重试。';
          return;
        }
        this.openTerminal();
      } }
    });
  }

  build() {
    Column({ space: 10 }) {
      Text('按需安装到当前 Debian 可写盘。不会改动正在使用的终端或切换默认 Shell。')
        .fontSize(14).lineHeight(22).fontColor(this.palette.secondary).width('100%')
      if (this.message) {
        Text(this.message).id('tools-status').fontSize(14).fontColor(this.palette.secondary).width('100%')
      }
      Row({ space: 10 }) {
        Button('刷新状态').id('tools-refresh').fontSize(14).height(42).borderRadius(9)
          .backgroundColor(this.palette.raised).fontColor(this.palette.foreground)
          .enabled(!this.loading).onClick(() => { this.refresh(); })
        Button(this.selected.length ? '安装所选（' + this.selected.length + '）' : '请选择工具')
          .id('tools-install').fontSize(15).height(42).layoutWeight(1).borderRadius(9)
          .backgroundColor(this.palette.accent).fontColor(this.palette.onAccent)
          .enabled(this.available && this.selected.length > 0).onClick(() => { this.confirm(); })
      }.width('100%')
      ForEach(optionalTools, (tool: OptionalTool) => {
        Button({ type: ButtonType.Normal }) {
          Row({ space: 12 }) {
            Column({ space: 3 }) {
              Text(tool.name).fontSize(16).fontWeight(FontWeight.Medium).fontColor(this.palette.foreground).width('100%')
              Text(tool.description).fontSize(13).fontColor(this.palette.secondary).width('100%')
            }.layoutWeight(1)
            if (this.installed.includes(tool.name)) {
              Text('已安装').fontSize(13).fontColor(this.palette.secondary)
            } else {
              Checkbox().select(this.selected.includes(tool.name)).selectedColor(this.palette.accent)
                .hitTestBehavior(HitTestMode.None).accessibilityLevel('no')
            }
          }.padding(12).width('100%')
        }.id('tool-' + tool.name).width('100%').borderRadius(10)
          .backgroundColor(this.selected.includes(tool.name) ? this.palette.selected : this.palette.raised)
          .stateEffect(this.available && !this.installed.includes(tool.name))
          .hitTestBehavior(this.available && !this.installed.includes(tool.name) ? HitTestMode.Default : HitTestMode.None)
          .accessibilitySelected(this.selected.includes(tool.name))
          .onClick(() => { this.toggle(tool.name); })
      }, (tool: OptionalTool) => tool.name)
    }.width('100%')
  }
}
