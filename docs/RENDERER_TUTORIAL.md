# Renderer tutorial: DirectX 12 or DirectX 11

From version 0.0.6 the game can draw its picture with **DirectX 11** as well as **DirectX 12**. This short tutorial shows
how to choose between them, which one to pick, and what to do if the game does not start.

Both renderers draw the **same picture**: the game's original-picture checks match pixel for pixel on both (with
*Enhanced draw distance* on, a few pixels in a far view can differ by the smallest shade). They also run the game exactly
the same way. The only difference is which part of your graphics driver does the drawing.

## Contents

- [Which one should I use?](#which-one-should-i-use)
- [Change the renderer](#change-the-renderer)
- [If the game does not start](#if-the-game-does-not-start)
- [For players who like files](#for-players-who-like-files)

## Which one should I use?

| Choice | What it does | Use it when |
|---|---|---|
| **Automatic** (the default) | Uses DirectX 12. If DirectX 12 cannot start on your PC, the game uses DirectX 11 by itself. | Almost always. Leave it here unless you have a reason. |
| **DirectX 12** | Always DirectX 12. | You want to be sure DirectX 12 is used. |
| **DirectX 11** | Always DirectX 11. | Your graphics card is older, its driver has trouble with DirectX 12, or the game crashes, freezes or shows wrong colours with DirectX 12. |

If you are not sure, keep *Automatic*. If something looks or feels wrong, try *DirectX 11*: it is one click and you can
always switch back.

## Change the renderer

The game reads this setting when it starts, so close the game first (or change it now and restart the game afterwards).

1. Open the Start menu and click *Settings* in the game's folder there, or open the folder where you installed the game
   and double-click `Settings.exe`.
2. Click **Display** in the list of pages on the left.
3. At the top of the page you find **Renderer** with three buttons: *Automatic*, *DirectX 12* and *DirectX 11*. Click the
   one you want.
4. Click **Save** at the bottom. The line at the bottom says the settings were saved.
5. Start the game. It now draws with the renderer you chose.

To go back, do the same and click *Automatic* (or the other renderer), then *Save*.

## If the game does not start

- **The game closes or shows an error right away:** open *Settings*, choose **DirectX 11**, *Save*, and start the game
  again.
- **It still does not start with DirectX 11:** update your graphics driver from your graphics card maker's website
  (NVIDIA, AMD or Intel), then try *Automatic* again.
- **Wrong colours, flickering or a black screen with one renderer:** switch to the other one. If the problem stays with
  both, it is not the renderer; please report it on the project's GitHub page with your graphics card's name.

## For players who like files

The choice is kept in `display.cfg` in the game's folder, as the line `graphics_api=dx12` or `graphics_api=dx11`. No such
line means *Automatic*. The game can also be started with `--graphics-api dx11` (or `dx12`, `auto`), which wins over the
file. After a run, `session-report.json` in the game's folder names the renderer that was used (`graphics_api_active`)
and, when *Automatic* had to fall back, why (`graphics_api_fallback`).

The [Settings tutorial](SETTINGS_TUTORIAL.md) walks through every other page of the *Settings* program, and the
[Settings guide](SETTINGS_GUIDE.md) lists every setting in tables.
