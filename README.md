# Explorer Tab Groups

A standalone Windhawk mod that adds persistent, named tab groups to native Windows 11 File Explorer.

## Features

- Named, colored tab groups with inline headers and member counts.
- Expand and collapse groups without closing their tabs.
- Drag tabs between groups, reorder groups, rename groups, and change colors.
- Save groups automatically; close and restore individual groups or all saved groups.
- Reapply group membership and expanded/collapsed states to matching open tabs.
- Responsive tab widths and horizontal navigation keep the new-tab button accessible.

## Installation

Requires 64-bit Windows 11 File Explorer with native tabs and [Windhawk](https://windhawk.net/).

1. Open [explorer-tab-groups.wh.cpp](explorer-tab-groups.wh.cpp) and copy its entire source.
2. In Windhawk, create a new mod, replace its template source, then compile and enable it.
3. Open File Explorer. Use **Groups** in the command bar or right-click a tab to create a group.

## Saved groups and session restoration

Groups are saved locally in `%LOCALAPPDATA%\ExplorerTabGroups`. Use **Groups > Saved groups** to reopen a saved group.

For automatic restoration of your previous Explorer tabs, use [Explorer Persistent Tab History](https://github.com/sudharsan-ak/explorer-tab-history) alongside this mod. Tab History restores the tabs; Tab Groups restores their group membership, names, colors, and collapsed or expanded states. Full folder paths are verified, including folders with identical display names. Matching may take a few seconds after opening Explorer.

## Compatibility

The mod uses native Explorer UI internals, which may vary across Windows builds. Other XAML diagnostics consumers, such as File Explorer Styler or UWPSpy, may conflict. If necessary, disable them and restart Explorer after enabling or updating the mod.

**Version:** 0.1 (initial release)

## Project resources

[Changelog](CHANGELOG.md) · [Testing checklist](docs/testing-checklist.md) · [MIT License](LICENSE)
