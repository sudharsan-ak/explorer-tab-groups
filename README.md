# Explorer Tab Groups

A standalone Windhawk mod in development for grouping tabs in Windows 11 File Explorer.

## Roadmap

- [x] Confirm WinUI runtime availability
- [x] Detect native WinUI tab controls
- [x] Add a Groups menu within the existing tab strip
- [ ] Create named, colored groups
- [ ] Render inline group labels and collapse/expand grouped tabs
- [ ] Save and reopen groups
- [ ] Verify compatibility with Explorer Tab History

## Stage 3: Window-local groups (v0.3.0)

Stage 2 passed on the test machine, including multiple windows and cleanup when disabled.

1. Disable the previous build and restart Explorer. Keep Explorer Tab History, File Explorer Styler and UWPSpy disabled during testing.
2. Update the standalone mod with [explorer-tab-groups.wh.cpp](explorer-tab-groups.wh.cpp), compile, and enable logging.
3. Open three tabs. Use Groups > Create new group; enter a name and choose a color. The current tab becomes a member.
4. Select another tab and use Groups > the group > Add current tab. Verify the count and listed members.
5. Test removing the current tab, renaming/changing color, ungrouping, and closing a grouped tab.
6. Open another Explorer window and confirm its groups are independent. Disable the mod and verify UI cleanup.

Groups are in-memory only. No inline labels, tab hiding, group persistence, or changes to Explorer tab ordering are implemented yet. Windows compilation and runtime validation are pending. Restart Explorer before upgrading or retesting.

[Explorer Tab History](https://github.com/sudharsan-ak/explorer-tab-history) remains unchanged.
