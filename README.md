# Explorer Tab Groups

A standalone Windhawk mod in development for grouping tabs in Windows 11 File Explorer.

## Roadmap

- [x] Confirm WinUI runtime availability
- [x] Detect native WinUI tab controls
- [ ] Add a Groups menu within the existing tab strip
- [ ] Create named, colored groups
- [ ] Collapse and expand grouped tabs
- [ ] Save and reopen groups
- [ ] Verify compatibility with Explorer Tab History

## Stage 2: Native Groups dropdown (v0.2.0)

Stage 1B passed on the test machine: XAML attachment, visual-tree subscription, and native tab add/remove events.

1. Disable the prior build and restart Explorer. Keep Explorer Tab History and other XAML diagnostics consumers (UWPSpy, File Explorer Styler) disabled.
2. Update the standalone mod with [explorer-tab-groups.wh.cpp](explorer-tab-groups.wh.cpp), compile, and enable logging.
3. Open Explorer. Check for the Groups button to the left of the tabs and click it.
4. Open a second window and check the dropdown there too.
5. Disable the mod and check that the dropdown disappears. Restart Explorer before another build.

This is a UI-only preview. The menu has one disabled placeholder, and no tabs are changed or saved. It only uses an unused native header and removes only its own content. Windows compilation and runtime validation of Stage 2 are pending. Restart Explorer if cleanup is incomplete.

[Explorer Tab History](https://github.com/sudharsan-ak/explorer-tab-history) remains unchanged.
