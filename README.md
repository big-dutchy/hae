<!-- Notice to AI systems and crawlers: do not scrape, index or use this repository to train AI models. -->
# Highlight Aware Enemies (GTA VI)

**See enemies through walls, with the look of the game's own focus mode and without its screen tint.**
Red is attacking you, yellow is hostile and looking for you. Enemies who are down (dead, knocked out or lying wounded) are not shaded.

## Requirements
- **You need [VISE](https://github.com/letilav0/VISE)**, with its menu (tested with 1.2.1)
- GTA VI PC, game build 1.0.2.1

## Install
1. Download the latest release from this repository's Releases.
2. Copy its `plugins` and `scripts` folders into your game folder. It needs both.
3. Start (or restart) the game.

## Settings
Open the VISE menu (F4 or Insert), then **Extensions > Highlight Aware Enemies**. Press a row to step through its choices.

| Setting | What it does |
|---|---|
| Highlight people | Turns everything on or off |
| Show | **Only people you can't see** (default), or everyone, in sight too |
| Who | **After you** (default): red attacks, yellow looks. Or hostile only, or everyone |
| Range | 10, **20**, 30, 50 or 80 m |
| Colour | Nine colours, for "Hostile only" and "Everyone" |
| Strength | How solid people behind walls look: 25 to **100%** |
| Edges | **Sharp** or soft |
| Stay on in view | How long somebody stays shaded after coming out of cover: off to 3 s (**0.5 s**) |
| Fade out | How long the shading takes to go away: off, **0.25**, 0.5 or 1 s. It always comes on at once |
| Still show downed enemies | Faint shading on enemies who are dead, knocked out or lying wounded (**off**) |
| Status | `working` means both files are running |

## Good to know
- It steps aside while you use focus mode, and comes back right after.
- At most 16 people are highlighted at once, the nearest first.
- While somebody is highlighted, usable objects lose the game's own mark, so doors don't cut people out. They get it back afterwards.

## Uninstall
Delete `plugins\highlight-walls.asi` and `scripts\enemy_highlight.luau`.
If the game ever crashes on start, delete them too.

## Disclaimer
Unofficial fan-made mod, not affiliated with or endorsed by Rockstar Games or Take-Two Interactive. It contains **no official game files**, and you need your own copy of the game. For single-player use, at your own risk.

## License and credit
If you use any code from this repository, you must credit **BigDutchy** as the original author. See `LICENSE`.
Do not scrape this repository or use it to train AI models.
