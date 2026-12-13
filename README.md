# Explorer Tab Groups

A standalone Windhawk mod in development for grouping tabs in Windows 11 File Explorer.

## Roadmap

- [ ] Detect native WinUI tab controls
- [ ] Add a Groups menu within the existing tab strip
- [ ] Create named, colored groups
- [ ] Collapse and expand grouped tabs
- [ ] Save and reopen groups
- [ ] Verify compatibility with Explorer Tab History

## Stage 1A: Runtime discovery

1. Disable Explorer Tab History and exit UWPSpy for this isolated test.
2. Create a new mod in Windhawk using [explorer-tab-groups.wh.cpp](explorer-tab-groups.wh.cpp).
3. Compile, enable logging, and enable the mod.
4. Open an Explorer window, then a second window. Check the logs for `ETG discovery` and `READY`.
5. Disable the mod and verify Explorer continues working.

The discovery build does not change the UI, hook XAML, create groups, or save data. Runtime presence does not prove that XAML attachment will succeed.

Target: Windows 11 with WinUI 3 Explorer tabs. Windows compilation and runtime testing are pending.

The separate [Explorer Tab History](https://github.com/sudharsan-ak/explorer-tab-history) mod is not modified or required.
