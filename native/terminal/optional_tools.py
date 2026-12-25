# SPDX-License-Identifier: GPL-2.0-only
"""Accept only the optional packages offered by the local Debian settings page."""
import subprocess
import time

PACKAGES = ('tmux', 'vim', 'htop', 'tree', 'wget', 'zip', 'rsync', 'ripgrep',
            'fd-find', 'fzf', 'zsh', 'python3-pip', 'python3-venv', 'ncdu')


class ToolQuery:
    """A cold dpkg database read must not stall unrelated PTYs."""
    def __init__(self):
        self.process = None

    def start(self):
        if self.process is None:
            self.deadline = time.monotonic() + 15
            # Only a package/status pair per allowlisted package goes to stdout.
            self.process = subprocess.Popen(
                ['/usr/bin/dpkg-query', '-W', '-f=${Package} ${Status}\n', *PACKAGES],
                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)

    def close(self):
        if self.process is not None:
            if self.process.poll() is None:
                self.process.kill()
            self.process.wait()
            self.process.stdout.close()
            self.process = None

    def poll(self):
        if self.process is None:
            return None
        code = self.process.poll()
        if code is None and time.monotonic() < self.deadline:
            return None
        try:
            # Exit 1 means a mix of installed and unknown packages.
            if code not in (0, 1):
                return dict(message='无法读取 Debian 软件包状态')
            lines = set(self.process.stdout.read().splitlines())
            return dict(installed=[p for p in PACKAGES if p + ' install ok installed' in lines])
        finally:
            self.close()


def install_command(packages):
    if (not isinstance(packages, list) or not packages or len(packages) > len(PACKAGES)
            or not all(p in PACKAGES for p in packages) or len(set(packages)) != len(packages)):
        raise ValueError('Invalid optional packages')
    # Never type into the active (possibly SSH) shell. Use a new local PTY and
    # separate argv entries. Leave APT's package/space prompt interactive.
    script = '''
/usr/bin/sudo -n /usr/bin/apt-get update &&
/usr/bin/sudo -n /usr/bin/apt-get install --no-install-recommends --no-remove --no-upgrade "$@"
status=$?
if [ "$status" -eq 0 ]; then
    printf '\\n安装流程已结束。请回到扩展工具查看安装状态。\\n'
else
    printf '\\n安装未完成，请查看上方的 APT 提示。\\n'
fi
exit "$status"
'''
    return ['/bin/sh', '-c', script, 'harmosail-tools', *packages]
