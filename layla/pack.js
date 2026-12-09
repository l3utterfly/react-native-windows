#!/usr/bin/env node
// Builds the react-native-windows npm tarball for this fork.
//
// The published package is the built output of vnext/, which needs the whole monorepo
// toolchain. This fork only changes files that are published as they are (native sources and
// plain .js under src-win/Libraries), so the tarball is made by taking the upstream npm package
// of the same version and laying the fork's changed files over it. A changed file with no
// published counterpart stops the script: it needs the real monorepo build.
//
// Usage: node layla/pack.js [--out <dir>]
// Output: <out>/react-native-windows-<version>-layla.<n>.tgz, n = commits on top of upstream.

'use strict';

const {execFileSync} = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const repoRoot = path.resolve(__dirname, '..');
const outArg = process.argv.indexOf('--out');
const outDir = path.resolve(outArg >= 0 ? process.argv[outArg + 1] : path.join(__dirname, 'dist'));

const isWindows = process.platform === 'win32';
// bsdtar from System32: Git's tar reads "C:" as a remote host.
const tar = isWindows ? path.join(process.env.SystemRoot, 'System32', 'tar.exe') : 'tar';

function run(command, args, cwd) {
  return execFileSync(command, args, {cwd, encoding: 'utf8', maxBuffer: 1 << 28, shell: false});
}
function git(...args) {
  return run('git', args, repoRoot);
}
function npm(args, cwd) {
  // npm is a .cmd shim on Windows, which execFile cannot start without a shell.
  return execFileSync(`npm ${args.join(' ')}`, {cwd, encoding: 'utf8', shell: true});
}

const version = JSON.parse(git('show', 'HEAD:vnext/package.json')).version;
const baseTag = `react-native-windows_v${version}`;
git('rev-parse', '--verify', '--quiet', `${baseTag}^{commit}`);
if (git('status', '--porcelain', '--', 'vnext').trim()) {
  throw new Error('vnext/ has uncommitted changes; the tarball is built from HEAD.');
}
const revision = git('rev-list', '--count', `${baseTag}..HEAD`).trim();

// Folders of vnext/ that are published unchanged, from the package's own "files" list.
const work = fs.mkdtempSync(path.join(os.tmpdir(), 'rnw-layla-'));
const baseTgz = npm(['pack', `react-native-windows@${version}`, '--silent'], work).trim().split(/\r?\n/).pop();
run(tar, ['-xf', baseTgz], work);
const pkgDir = path.join(work, 'package');

// vnext path -> package path, or null when the file is not part of the package.
function publishedPath(vnextPath) {
  if (vnextPath.startsWith('src-win/Libraries/')) {
    return vnextPath.slice('src-win/'.length);
  }
  if (/(^|\/)[^/]*(UnitTests|IntegrationTests)\//.test(vnextPath)) {
    return null;
  }
  return vnextPath;
}

const changes = git('diff', '--name-status', '--no-renames', baseTag, 'HEAD', '--', 'vnext')
  .split('\n')
  .filter(Boolean)
  .map(line => {
    const [status, file] = line.split('\t');
    return {status, vnextPath: file.slice('vnext/'.length)};
  });

const unsupported = [];
let applied = 0;
for (const {status, vnextPath} of changes) {
  const target = publishedPath(vnextPath);
  if (target === null) {
    continue;
  }
  const dest = path.join(pkgDir, target);
  if (status === 'D') {
    fs.rmSync(dest, {force: true});
    applied++;
    continue;
  }
  const isPlainCopy = !vnextPath.startsWith('src-win/') || /\.js$/.test(vnextPath);
  // A modified file must already be published at that path. A new one must sit beside
  // published files, which is true of native sources and false of anything generated.
  const known = status === 'A' ? fs.existsSync(path.dirname(dest)) : fs.existsSync(dest);
  if (!isPlainCopy || !known) {
    unsupported.push(`${status} vnext/${vnextPath}`);
    continue;
  }
  fs.mkdirSync(path.dirname(dest), {recursive: true});
  let content = execFileSync('git', ['show', `HEAD:vnext/${vnextPath}`], {cwd: repoRoot, maxBuffer: 1 << 28});
  // Upstream publishes some files with CRLF. Keep each file's published line endings, so the
  // package differs from upstream only where the fork does.
  if (status !== 'A' && fs.readFileSync(dest).includes('\r\n')) {
    content = Buffer.from(content.toString('utf8').replace(/\r?\n/g, '\r\n'), 'utf8');
  }
  fs.writeFileSync(dest, content);
  applied++;
}
if (unsupported.length) {
  throw new Error(
    'These changes are not published as plain copies and need the monorepo build:\n  ' + unsupported.join('\n  '),
  );
}

const packed = npm(['pack', '--silent'], pkgDir).trim().split(/\r?\n/).pop();
fs.mkdirSync(outDir, {recursive: true});
const outFile = path.join(outDir, `react-native-windows-${version}-layla.${revision}.tgz`);
fs.copyFileSync(path.join(pkgDir, packed), outFile);
fs.rmSync(work, {recursive: true, force: true});

console.log(`${applied} files over react-native-windows@${version} (${git('rev-parse', '--short', 'HEAD').trim()})`);
console.log(outFile);
