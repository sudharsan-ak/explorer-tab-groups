# Windows testing checklist

Use 64-bit Windows 11 with native File Explorer tabs and Windhawk. Use disposable folders and test tabs. Back up important saved group data in `%LOCALAPPDATA%\ExplorerTabGroups` before destructive tests.

## Basic grouping

- [ ] Compile the mod in Windhawk and enable it. Confirm the Groups command appears.
- [ ] Create two named groups with different colors; add and remove tabs.
- [ ] Expand and collapse each group. Verify that collapsing does not close tabs.
- [ ] Rename a group, change its color, and drag a tab between groups.
- [ ] Move an entire group using its grip. Verify member order and collapse state.
- [ ] Open many tabs and resize Explorer. Confirm the new-tab button stays accessible and overflow navigation works.
- [ ] Close an ungrouped tab while another visible ungrouped tab remains. Confirm a collapsed group does not unnecessarily expand.

## Persistence

- [ ] Close one group using **Close group**. Verify it remains in **Groups > Saved groups**.
- [ ] Restore that group individually. Confirm its folders and name/color return.
- [ ] Close both groups, then use **Restore all groups**. Verify unrelated tabs are retained.
- [ ] Ungroup using **Ungroup (keep tabs open)**. Confirm tabs remain open.
- [ ] Delete a disposable inactive saved group. Confirm it is removed only from saved groups.
- [ ] Close and reopen the Explorer window. Confirm saved groups are still available.

## Combined session restoration

Enable [Explorer Persistent Tab History](https://github.com/sudharsan-ak/explorer-tab-history) and its **Continue where you left off** setting.

- [ ] Create two groups, each containing folders with identical display names but different full paths (for example, `Project A\Results` and `Project B\Results`).
- [ ] Leave an ungrouped tab open. Close the Explorer window and reopen it; allow time for tab restoration and folder verification.
- [ ] Verify both groups are reconstructed without duplicate tabs or incorrect membership.
- [ ] Repeat with both groups collapsed, both expanded, and one expanded/one collapsed.
- [ ] Verify that an available ungrouped tab can remain visible without automatically expanding a collapsed group.
- [ ] Test restoration across multiple Explorer windows; never assume ambiguous matches must be assigned automatically.

## Cleanup and troubleshooting

- [ ] Disable Tab Groups and restart Explorer. Confirm native tabs remain usable.
- [ ] If initialization or layout is inconsistent, disable other XAML diagnostics consumers (for example, File Explorer Styler or UWPSpy), restart Explorer, and retest.
- [ ] Enable Windhawk logging when reporting a failure. Include the mod version, Windows build, enabled Explorer mods, and relevant log output. Remove personal folder paths before sharing logs.

This is a manual regression checklist, not a claim that every scenario has been tested on every Windows build.
