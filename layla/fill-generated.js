#!/usr/bin/env node
// Completes vnext/ as the react-native-windows npm package, so an app can install the folder
// itself (`file:<this repo>/vnext`) instead of a packed tarball.
//
// The published package is vnext/ plus what upstream's monorepo build generates: React Native's
// JS libraries with the Windows overrides laid over them, codegen output, the C++ header layout
// and so on. All of that is gitignored in vnext/. This script takes it from upstream's published
// package of the same version, file by file:
//   - a file git tracks at the same path in vnext/ is the fork's own and is left alone;
//   - a file with a tracked counterpart under vnext/src-win/ (the JS overrides: Libraries/,
//     src/, index.windows.js) is copied from there, so a fork change to an override reaches it;
//   - anything else is copied from upstream's package.
// Only files whose content differs are written, so MSBuild's incremental build survives a rerun.
// Files an earlier run wrote that the package no longer has are removed.
//
// The package also leaves out the NuGet lock files (`!packages*.lock.json` in its "files"). With
// them present, an app's restore fails (NU1005: lock files are off for consumers but one exists),
// so this checkout is made sparse: they stay out of the working tree without showing as deleted.
//
// Limit: the TypeScript overrides (src-win/**/*.ts, *.tsx) are compiled by the monorepo build, so
// a fork change to one is not picked up here.
//
// Usage: node layla/fill-generated.js
// The upstream package is cached in layla/.cache/.

'use strict';

const {execFileSync} = require('child_process');
const fs = require('fs');
const path = require('path');

const repoRoot = path.resolve(__dirname, '..');
const vnext = path.join(repoRoot, 'vnext');
const cache = path.join(__dirname, '.cache');
// The files this script wrote. It also tells MSBuild that vnext/ is installed in an app, not built
// in this repository (vnext/Directory.Build.props).
const manifestPath = path.join(vnext, '.layla-generated-files.json');

// bsdtar from System32: Git's tar reads "C:" as a remote host.
const tar = process.platform === 'win32' ? path.join(process.env.SystemRoot, 'System32', 'tar.exe') : 'tar';

function git(...args) {
  return execFileSync('git', args, {cwd: repoRoot, encoding: 'utf8', maxBuffer: 1 << 28});
}

/** Upstream's published package of `version`, unpacked once into the cache. */
function upstreamPackage(version) {
  const dir = path.join(cache, `react-native-windows-${version}`);
  const pkg = path.join(dir, 'package');
  if (fs.existsSync(path.join(pkg, 'package.json'))) return pkg;
  const work = `${dir}.partial`;
  fs.rmSync(work, {recursive: true, force: true});
  fs.mkdirSync(work, {recursive: true});
  // npm is a .cmd shim on Windows, which execFile cannot start without a shell.
  const tgz = execFileSync(`npm pack react-native-windows@${version} --silent`, {cwd: work, encoding: 'utf8', shell: true})
    .trim()
    .split(/\r?\n/)
    .pop();
  execFileSync(tar, ['-xf', tgz], {cwd: work});
  fs.rmSync(path.join(work, tgz));
  fs.rmSync(dir, {recursive: true, force: true});
  fs.renameSync(work, dir);
  return pkg;
}

function listFiles(root, rel = '', out = []) {
  for (const entry of fs.readdirSync(path.join(root, rel), {withFileTypes: true})) {
    const child = rel ? `${rel}/${entry.name}` : entry.name;
    if (entry.isDirectory()) listFiles(root, child, out);
    else out.push(child);
  }
  return out;
}

// Sparse-checkout patterns: everything but vnext/'s NuGet lock files, which the package leaves out.
const SPARSE = ['/*', '!/vnext/**/packages*.lock.json'];
function excludeLockFiles() {
  let current = [];
  try {
    if (git('config', '--bool', 'core.sparseCheckout').trim() === 'true') {
      current = git('sparse-checkout', 'list').split(/\r?\n/).filter(Boolean);
    }
  } catch {
    // core.sparseCheckout unset
  }
  if (current.join('\n') !== SPARSE.join('\n')) {
    git('sparse-checkout', 'set', '--no-cone', ...SPARSE);
  }
}

excludeLockFiles();
const version = JSON.parse(fs.readFileSync(path.join(vnext, 'package.json'), 'utf8')).version;
const pkg = upstreamPackage(version);
const tracked = new Set(
  git('ls-files', '-z', '--', 'vnext')
    .split('\0')
    .filter(Boolean)
    .map(file => file.slice('vnext/'.length)),
);

const generated = [];
let written = 0;
for (const rel of listFiles(pkg)) {
  if (tracked.has(rel)) continue;
  const override = `src-win/${rel}`;
  const source = tracked.has(override) ? path.join(vnext, override) : path.join(pkg, rel);
  const dest = path.join(vnext, rel);
  generated.push(rel);
  const content = fs.readFileSync(source);
  if (fs.existsSync(dest) && fs.readFileSync(dest).equals(content)) continue;
  fs.mkdirSync(path.dirname(dest), {recursive: true});
  fs.writeFileSync(dest, content);
  written++;
}

// Files an earlier run wrote that this package no longer has (after a version change).
let removed = 0;
const current = new Set(generated);
const previous = fs.existsSync(manifestPath) ? JSON.parse(fs.readFileSync(manifestPath, 'utf8')) : [];
for (const rel of previous) {
  if (current.has(rel) || tracked.has(rel)) continue;
  const stale = path.join(vnext, rel);
  if (fs.existsSync(stale)) {
    fs.rmSync(stale);
    removed++;
  }
}
fs.writeFileSync(manifestPath, JSON.stringify(generated));

// What a run writes must never show up as a change in this repository: every file it wrote is
// gitignored in vnext/. A new upstream version that publishes a file outside those patterns stops
// here, before anyone commits it.
const untracked = git('status', '--porcelain', '-z', '--untracked-files=all', '--', 'vnext')
  .split('\0')
  .filter(line => line.startsWith('?? '))
  .map(line => line.slice(3 + 'vnext/'.length))
  .filter(rel => current.has(rel));
if (untracked.length) {
  throw new Error(`Generated files that vnext/.gitignore does not cover:\n  ${untracked.join('\n  ')}`);
}

console.log(
  `react-native-windows@${version}: ${generated.length} generated files, ${written} written, ${removed} removed`,
);
