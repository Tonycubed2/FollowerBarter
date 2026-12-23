# Follower Barter

SKSE plugin for Skyrim SE 1.5.97 and AE 1.6.x (Steam and GOG): sell items straight from your followers' inventories in the Barter menu.

Nexus Mods: https://www.nexusmods.com/skyrimspecialedition/mods/204029

## In game
1. Open a merchant's Barter menu with your followers nearby.
2. A row of buttons shows at the top: **You** and each follower's name.
3. Click a follower: your side of the list shows their items. Sell as usual; the item goes from the follower to the merchant and the gold goes to you.
4. Click **You** to go back (closing the menu always does).

**Controller:** hold **View / Back** and press the D-pad left or right to move to the previous or next button. While it is held the D-pad's left and right only switch the row. The button to hold can be changed in the F1 menu or with `iControllerHold` (`bController=0` switches it off).

With Nether's Follower Framework, a follower's NFF **Extra Storage** and NFF **outfit satchel** get their own buttons ("Lydia's storage", "Lydia's satchel") when they hold items; sell from them the same way. Without NFF, or when they are empty, there are no extra buttons (switch off: F1 menu or `bNFFStorage=0`).

**Auri** (Song of the Green) keeps the items you give her in her own storage chest; that chest gets an "Auri's storage" button the same way.

Nothing is moved into your pack, so a crash can't lose items. Prices, Speech, merchant gold and stolen-item rules are the game's own. Followers' worn and held gear is not listed.

Settings: F1 menu (SKSE Menu Framework) page "Follower Barter", or `SKSE/Plugins/FollowerBarter.ini`. Log: `Documents\My Games\Skyrim Special Edition\SKSE\FollowerBarter.log`.

## Limits
- Skyrim SE 1.5.97 and AE 1.6.x (1.6.640 ... 1.6.1170, GOG 1.6.1179). Not for Skyrim VR.
- Each game version finds the five spots it hooks at startup (from the Address Library IDs of BarterMenu::Accept SE 50003 / AE 50947 and the Barter list update SE 50014 / AE 50958, plus exact instruction patterns). On AE every spot is checked against its AE ID. If a spot is missing or was changed by another mod, it turns itself off and logs which one.
- Buying always goes to your pack. Only nearby followers get a button; summons are left out. Mouse only.

## Building
Visual Studio 2022, CMake, vcpkg, CommonLibSSE NG (https://github.com/alandtse/CommonLibSSE-NG, branch `ng`; set `CommonLibSSEPath_NG` or place it at `C:/dllmaker/CommonLibSSE-NG`).
```
cmake --preset vs2022-windows
cmake --build build --config Release
```

## License
GPL-3.0-or-later (see `COPYING` and `NOTICE.txt`). Built with CommonLibSSE NG, which is GPL-3.0-or-later with the Modding Exception and GPL-3.0 Linking Exception (`licenses/CommonLibSSE-NG-EXCEPTIONS.md`). Third-party licenses are in `licenses/`.
