### Changed — Dev-kit feed opkg sha256 option confirmed (#2854)

**The `sha256` PACKAGECONFIG name in `alp-devkit-feed.inc` is confirmed against the scarthgap opkg 0.6.3 recipe.** The "unverified" caveat in the comment is gone; the feed-build tune-arch closure (item 2) still needs a real feed build (Refs #2854).
