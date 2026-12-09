// Real production TinyEMU/N-API host build; only adapt its socket to stdio.
import { pathToFileURL } from 'node:url';
import { writeSync } from 'node:fs';
const [source, directory, config] = process.argv.slice(2);
const { loadLinuxNative } = await import(pathToFileURL(`${source}/runtime/ohos/linux/native-session.mjs`));
const vm = loadLinuxNative({ nativeLibraryDirectory: directory }).create(config);
vm.socket.pipe(process.stdout);
process.stdin.pipe(vm.socket, { end: false });
let stopping = false;
async function stop() {
  if (stopping) return;
  stopping = true;
  vm.requestStop();
  const result = await vm.join();
  writeSync(2, JSON.stringify({ nativeJoin: result }) + '\n');
  vm.socket.destroy();
  process.stdin.destroy();
  // This dedicated host process has no further jobs after confirmed join.
  // Explicit exit also retires the inherited stdio pipe handles.
  process.exit(result.joined && [-3, -4].includes(result.apiResult) && !result.retirementError ? 0 : 1);
}
process.stdin.on('end', stop);
process.on('SIGTERM', stop);
vm.socket.on('error', error => { process.stderr.write(String(error) + '\n'); stop(); });
vm.socket.on('end', stop);
