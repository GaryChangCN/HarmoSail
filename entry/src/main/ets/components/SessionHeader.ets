import { AppPalette, makePalette } from '../theme/Appearance';
// SPDX-License-Identifier: GPL-2.0-only
export const sessionHeaderHeight: number = 46;

@Component
struct SessionSegment {
  @StorageLink('appPalette') palette: AppPalette = makePalette('blue', true);
  @Prop label: string;
  @Prop description: string;
  @Prop selected: boolean;
  @Prop available: boolean = true;
  controlId: string = '';
  segmentWidth: number = 44;
  activate: () => void = () => {};

  build() {
    Button({ type: ButtonType.Normal }) {
      Text(this.label).height(28).width('100%').textAlign(TextAlign.Center).fontSize(14).maxLines(1)
        .fontWeight(this.selected ? FontWeight.Bold : FontWeight.Medium)
        .fontColor(this.selected ? this.palette.selectedText : this.palette.muted)
        .borderRadius(7).backgroundColor(this.selected ? this.palette.selected : Color.Transparent)
    }.id(this.controlId).width(this.segmentWidth).height(44).padding({ left: 2, right: 2 }).borderRadius(8)
      .backgroundColor(Color.Transparent).enabled(this.available)
      .accessibilityText(this.description).accessibilitySelected(this.selected).onClick(this.activate)
  }
}

@Component
export struct SessionHeader {
  @StorageLink('appPalette') palette: AppPalette = makePalette('blue', true);
  @State availableWidth: number = 0;
  @Prop desktop: boolean = false;
  @Prop showControls: boolean = true;
  @Prop canDisplay: boolean = false;
  @Prop ready: boolean = false;
  @Prop mouseMode: boolean = false;
  @Prop keyboardOpen: boolean = false;
  toggleKeyboard: () => void = () => {};
  @Prop canMouse: boolean = false;
  setMouseMode: (enabled: boolean) => void = () => {};
  @Prop status: string = '';
  selectTerminal: () => void = () => {};
  selectDesktop: () => void = () => {};
  openSettings: () => void = () => {};
  @Prop hasTerminals: boolean = false;
  @Prop terminalName: string = '';
  openTerminals: () => void = () => {};

  @Builder
  group(inputModes: boolean) {
    Stack() {
      Rect().width('100%').height(32).radius(9).fill(this.palette.surface)
        .hitTestBehavior(HitTestMode.None).accessibilityLevel('no')
      Row() {
        if (inputModes) {
          SessionSegment({ label: '触摸', controlId: 'desktop-mode-touch', selected: !this.mouseMode,
            description: '直接触摸模式', activate: () => this.setMouseMode(false) })
          SessionSegment({ label: '鼠标', controlId: 'desktop-mode-mouse', selected: this.mouseMode,
            description: '鼠标触控板模式', activate: () => this.setMouseMode(true) })
        } else {
          SessionSegment({ label: '终端', controlId: 'mobile-terminal', selected: !this.desktop,
            segmentWidth: 51, description: '终端', activate: this.selectTerminal })
          SessionSegment({ label: '桌面', controlId: 'mobile-desktop', selected: this.desktop, available: this.canDisplay,
            segmentWidth: 51, description: '桌面', activate: this.selectDesktop })
        }
      }
    }.height(44).width(inputModes ? 88 : 102)
  }

  build() {
    Row({ space: 2 }) {
      if (this.availableWidth >= 600) {
        Image(this.palette.dark ? $r('app.media.logo_white') : $r('app.media.logo_black')).width(24).height(24).accessibilityLevel('no')
        Text($r('app.string.app_name')).fontSize(17).fontWeight(FontWeight.Bold).fontColor(this.palette.foreground)
          .margin({ left: 4, right: 14 })
      }
      if (this.hasTerminals && !this.desktop) {
        Button('☰', { type: ButtonType.Normal }).id('terminal-sessions').width(36).height(44)
          .fontSize(19).padding(0).borderRadius(8).backgroundColor(Color.Transparent).fontColor(this.palette.secondary)
          .accessibilityText('终端会话，' + this.terminalName).onClick(this.openTerminals)
      }
      this.group(false)
      Blank()
      if (!this.desktop || this.availableWidth >= 600) {
        Text(this.hasTerminals && this.ready && !this.desktop ? this.terminalName : this.status).id('mobile-status').fontSize(12).maxLines(1)
          .fontColor(this.ready ? this.palette.accent : this.palette.warning).textOverflow({ overflow: TextOverflow.Ellipsis })
          .constraintSize({ maxWidth: this.availableWidth >= 600 ? 128 : 90 }).margin({ right: 6 })
      }
      if (this.desktop && this.showControls) {
        Button('键盘', { type: ButtonType.Normal }).id('desktop-keyboard').height(40).width(44)
          .fontSize(14).padding(0).borderRadius(8)
          .fontColor(this.keyboardOpen ? this.palette.selectedText : this.palette.secondary)
          .backgroundColor(this.keyboardOpen ? this.palette.selected : Color.Transparent)
          .accessibilityText(this.keyboardOpen ? '收起系统键盘' : '打开系统键盘')
          .accessibilitySelected(this.keyboardOpen).onClick(this.toggleKeyboard)
        if (this.canMouse) {
          if (this.availableWidth >= 320) {
            this.group(true)
          } else {
            SessionSegment({ label: this.mouseMode ? '鼠标' : '触摸', controlId: 'desktop-mode-toggle', selected: true,
              description: this.mouseMode ? '切换到直接触摸' : '切换到鼠标触控板',
              activate: () => this.setMouseMode(!this.mouseMode) })
          }
        }
      }
      Button({ type: ButtonType.Normal }) {
        SymbolGlyph($r('sys.symbol.gearshape')).fontSize(20).fontColor([this.palette.secondary])
      }.id('mobile-settings').width(44).height(44).padding(0).borderRadius(10)
        .backgroundColor(Color.Transparent).accessibilityText('HarmoSail 菜单，' + this.status).onClick(this.openSettings)
    }.height(sessionHeaderHeight).width('100%').padding({ left: 8, right: 4 }).backgroundColor(this.palette.background)
      .onAreaChange((_old: Area, area: Area) => { this.availableWidth = Number(area.width); })
  }
}
