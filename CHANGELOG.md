# Changelog

## Unreleased

- Add opt-in public-key SSH access for the Debian user in Network settings, with connection instructions and the host fingerprint. Disabling access now terminates active SSH sessions as well as closing the listener.
- Add a per-session Linux desktop screenshot permission switch. Keep capture disabled by default and revoke authorization when the switch is turned off.
- Add a GitHub Issues feedback entry and a compact, theme-aligned Settings back control.
- Open terminal window mode with the selected terminal's live output without starting the desktop. Return to the app for terminal input; desktop window mode continues showing the Linux desktop.
- Discover standard `.desktop` applications, show their names and icons, launch them using GIO, and refresh the desktop when entries change.
- Restrict unsupported persistent buffer mapping capabilities in Virgl to prevent black desktop rendering on affected hosts.
- Make the complete Kernarium ARM64 userspace engine the sole development backend. Keep native UML and Debian; remove the mixed-backend selector and libraries. AOT is not enabled in this backend.
- Reduce waiting for ordinary Node CLI startup, npm package installation and DSH Web startup. Commands and packages remain unmodified; cold starts and broader compatibility remain areas for improvement.
- Default new appearance settings to the existing Blue palette. Match the website to that palette, retain the black-background app icon, and use transparent black/white sail marks on light/dark surfaces.
- Restyle the session-restart notice with centered text and a themed dismiss control. Package open-source notices for the components actually included.
- Replace KDE Plasma with a Linux Wayland desktop rendered through EGL/OpenGL ES and Virgl. Add wallpaper, shortcuts, a taskbar and an independent Files window. Weston and the desktop start only when Desktop is selected; the terminal shares the same Debian without starting graphics.
- Support floating/maximized Linux windows, title-bar dragging and border resizing. Cache text textures and render at physical display resolution; opening the host keyboard does not switch desktop resolution.
- Correct GPU memory accounting for ordinary and packed 10-bit RGB buffers, preventing false allocation failures while display buffers overlap during resizing. Oversized floating windows may need manual repositioning after folding.
- Add independent PTY terminals with create, rename, close and switch actions in a full-width bottom half-sheet. Keep inline input, ANSI styling, scrollback and compact keyboard shortcuts.
- Add persistent System, Light and Dark appearance modes with Green, Blue, Purple and Graphite palettes under a distinct App Settings group. Organize Linux version, networking, preinstalled software, resources, background guidance and open-source notices into dedicated settings pages.
- Preinstall system-wide Node.js 26.14.0 and npm 11.21.3, using npmmirror by default, and official DeepSeek Harness 0.2.2-rc.5 with pinned dependencies. Remove Chromium from the default image. Forward host loopback port 8080 so the system browser can open Debian services and Harness's authenticated page.
- Provide a 2 GiB writable overlay with non-destructive expansion to 4 or 8 GiB. Verify and update the bundled read-only system while retaining writable user data. Keep online component installers for older Debian disks.
- Keep nested dependency notices and source references in Debian and expose the Harness license in About. Complete binaries remain subject to existing redistribution conditions.
- Refresh the English/Chinese README and website with current Pura X Max desktop, terminal, session and appearance captures, current build instructions and known limitations.

- Adopt a monochrome sail emblem across the application and website.
