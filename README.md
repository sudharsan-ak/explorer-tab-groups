# Explorer Tab Groups

A standalone Windhawk mod in development for grouping tabs in Windows 11 File Explorer.

## Roadmap

- [x] Confirm native WinUI runtime availability
- [ ] Detect native WinUI tab controls
- [ ] Add a Groups menu within the existing tab strip
- [ ] Create named, colored groups
- [ ] Collapse and expand grouped tabs
- [ ] Save and reopen groups
- [ ] Verify compatibility with Explorer Tab History

## Stage 1B: Native tab discovery (v0.1.2)

Stage 1A confirmed WinUI 3 and the diagnostics export in Microsoft's internal framework module on the test machine.

1. Disable Explorer Tab History, File Explorer Styler (if installed), and exit UWPSpy. Do not run competing XAML diagnostics consumers during this test.
2. Update the standalone mod in Windhawk with [explorer-tab-groups.wh.cpp](explorer-tab-groups.wh.cpp).
3. Compile, enable Mod logs, and open Explorer with several tabs.
4. Verify logs for `attach result=0x00000000`, `subscribe result=0x00000000`, and `ADD TabView` / `ADD TabViewItem`.
5. Open and close a tab, then test a second Explorer window. Send the log output.
6. Disable the diagnostic mod and restart Windows Explorer before any retest or upgrade. The test DLL is retained until process exit to avoid unloading while diagnostics callbacks can still reference it.

No UI changes or persistence are implemented. Diagnostics attachment is limited to the first available connection per Explorer process. Windows compilation and runtime validation are pending.

The independent [Explorer Tab History](https://github.com/sudharsan-ak/explorer-tab-history) mod remains unchanged.
