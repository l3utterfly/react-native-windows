# Layla fork of React Native Windows

Branch `layla-build` is upstream's `react-native-windows_v<version>` release tag plus Layla's
fixes, one commit per fix. `main` carries no Layla commits, so it syncs from upstream with a
fast-forward. Layla builds `Microsoft.ReactNative` from source out of the npm package, so
the fork is consumed as a tarball of that package.

## Releasing a change

1. Commit the fix on `layla-build` and push it.
2. `node layla/pack.js` writes `layla/dist/react-native-windows-<version>-layla.<n>.tgz`
   (`n` is the number of commits on top of upstream).
3. Publish it: `gh release create v<version>-layla.<n> <tgz> --target layla-build`.
4. In Layla's `windows/package.json`, point `react-native-windows` at the release asset URL and
   run `npm install` in `windows/`.

`pack.js` lays the changed files over upstream's published package instead of running the
monorepo build. That covers native sources and plain `.js` files under `src-win/Libraries`. It
stops on any other kind of change (for example a `.ts` source), which needs the real build.

## Moving to a new upstream version

Rebase the fixes onto the new release tag and force-push the branch:

    git fetch upstream tag react-native-windows_v<new>
    git rebase --onto react-native-windows_v<new> react-native-windows_v<old> layla-build
    git push --force-with-lease origin layla-build

Drop the commits that upstream has since fixed. The earlier state stays reachable through its
release tags (`v<old>-layla.<n>`).

`layla-build` follows release tags, not `main`: `main` targets a newer React Native than the
release Layla is on.
