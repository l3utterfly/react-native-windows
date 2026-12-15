# Layla fork of React Native Windows

Branch `layla-build` is upstream's `react-native-windows_v<version>` release tag plus Layla's
fixes, one commit per fix. `main` carries no Layla commits, so it syncs from upstream with a
fast-forward.

## How Layla uses it

Layla has this repository as a git submodule (`windows/modules/react-native-windows`) and installs
`vnext/` directly: `"react-native-windows": "file:modules/react-native-windows/vnext"` in its
`windows/package.json`. The submodule sits under Layla's `windows/`, so npm finds `vnext/`'s
dependencies in the Windows install, not in the mobile app's root `node_modules`. Layla builds `Microsoft.ReactNative` from source out of that folder, so a
fix reaches the app as soon as the submodule points at its commit. No package or release is made.

Two things make `vnext/` installable as it is:

- `vnext/package.json` has no `devDependencies`. npm installs a linked folder's devDependencies
  into the app (here a second `react-native`, TypeScript, Flow…). Keep this when rebasing.
- `node layla/fill-generated.js` adds what upstream's monorepo build generates and the npm
  package contains (React Native's JS libraries with the Windows overrides laid over them,
  codegen output, the C++ header layout: about 1,000 files, all gitignored). It takes them from
  upstream's published package of the same version, and copies the fork's own `src-win/`
  overrides over their published counterparts. It writes only files that changed, so MSBuild's
  incremental build survives. Layla's `windows/package.json` runs it on every `npm install`.
  After changing a JS override under `vnext/src-win/`, run it again.
- The manifest that script writes (`vnext/.layla-generated-files.json`) makes
  `vnext/Directory.Build.props` treat the folder as an installed package, as the npm package is:
  RNW sets `BuildingInRnwRepo` from `src-win/`, which would otherwise turn on SourceLink and its
  own NuGet lock files (and rewrite the tracked `packages.lock.json` files on restore).
- The script also makes this checkout sparse, leaving `vnext/`'s `packages*.lock.json` out of the
  working tree as the npm package does. With a lock file present and lock files off, NuGet refuses
  to restore (NU1005). `git sparse-checkout disable` brings them back for work on this repository.

A change to a TypeScript override (`src-win/**/*.ts`, `*.tsx`) is compiled by the monorepo build,
which this does not run: such a change needs that build.

## Making a change

1. In Layla's submodule, commit the fix on `layla-build` (one commit per fix) and push it.
2. Commit the submodule's new commit in Layla.

Never run `npm install` or `yarn` inside this repository when it is Layla's submodule: a
`node_modules` here would shadow the app's packages.

## Moving to a new upstream version

Rebase the fixes onto the new release tag and force-push the branch:

    git fetch upstream tag react-native-windows_v<new>
    git rebase --onto react-native-windows_v<new> react-native-windows_v<old> layla-build
    git push --force-with-lease origin layla-build

Drop the commits that upstream has since fixed. Then run `fill-generated.js` (it fetches the new
version's package and removes the files the old one had that the new one does not).

`layla-build` follows release tags, not `main`: `main` targets a newer React Native than the
release Layla is on.

## pack.js

`node layla/pack.js` still writes a tarball of the package (`layla/dist/`), made by laying the
fork's changes over upstream's published package. Layla no longer uses it; earlier Layla versions
installed releases `v<version>-layla.<n>` made this way.
