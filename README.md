# Let's Get On With It

Formerly Scene Skipper.

Skips cinematics and additional scenes with one key press, in The Last of Us
Part I and The Last of Us Part II: the cinematics the game lets the player
skip, scenes it gives no skip for, such as Part I's car ride and Part II's
truck and elevator rides, and the end credits. While a skip is offered, a
prompt in a corner of the screen names the key and what it skips. A controller
button can be set for the skip beside the key. Most skips are made as the
pause menu's Skip Cinematic makes one: the game starts the section the skip
goes to from its checkpoint.

Version 1.2.0, for The Last of Us Part I 1.1.5.0 (`tlou-i.exe`) and The Last
of Us Part II 1.6.10721.105 (`tlou-ii.exe`), both from Steam, with the version
numbers each game's Options menu shows. In any other version of the games it
does nothing, and says so in its log.

It loads through
[Endure and Survive: Universal Mod Loader](https://github.com/mwith77/Endure-and-Survive)
(called TLOU Plugin Loader up to version 1.1.0), version 2.0.0 or later, and
does nothing without it. Its settings page is drawn by
[Mod Menu Framework](https://github.com/mwith77/Mod-Menu-Framework), version
1.3.0 or later; without the framework the same settings are edited in the ini
directly.

The release ZIPs, one for each game, are on this repository's Releases page and
on Nexus Mods:
[The Last of Us Part I](https://www.nexusmods.com/thelastofuspart1/mods/233),
[The Last of Us Part II](https://www.nexusmods.com/thelastofuspart2/mods/870).
The loader is on Nexus Mods for
[The Last of Us Part I](https://www.nexusmods.com/thelastofuspart1/mods/226)
and [The Last of Us Part II](https://www.nexusmods.com/thelastofuspart2/mods/868),
and the framework for
[The Last of Us Part I](https://www.nexusmods.com/thelastofuspart1/mods/227)
and [The Last of Us Part II](https://www.nexusmods.com/thelastofuspart2/mods/869).

## What changed in 1.2.0

Since 1.1.0, released as Scene Skipper:

- Scene Skipper is renamed Let's Get On With It: `lets_get_on_with_it.dll` in
  `Mods\Let's Get On With It`, with its settings file `lets_get_on_with_it.ini`
  and its log `lets_get_on_with_it.log`. Its page file is
  `lets_get_on_with_it.menupage`, its page in Mod Configuration is LET'S GET ON
  WITH IT, and the page's first row is Enable Let's Get On With It.
- The settings are named `enableLetsGetOnWithIt`, `skipButton`,
  `skipControllerButton` (new), `showSkipPrompt`, `skipPromptCorner`,
  `skipPromptSize`, `skipPromptOpacity` and `skipPromptDuration`; Scene
  Skipper's were `enable-scene-skipper`, `skip-button` and so on.
- Part II, The Stadium: Abby's truck ride can be skipped, from her climb into
  the truck, to the ambush at its end.
- Part II, The Shortcut: Abby's elevator ride can be skipped, from the moment
  she steps in until the elevator stops at the top.
- Part II, Patrol: the chapter's first scene, Ellie and Dina on their horses
  above the town, can be skipped to the start of their ride.
- Both games: the end credits can be skipped.
- A controller button can be set for the skip, in a box beside the key on the
  Skip Button row; none is set at first. While a controller is in use, the
  prompt shows that button. The key and the button act only while the game's
  window is in front.
- Part II, Prologue: in Joel's story one press, during the Sony and Naughty Dog
  cards as well, lands at the start of the horse ride; before, it stopped at
  the cinematic before the ride, and a second press was needed.
- Part II: while the game's scripts keep the pause menu from opening, the key
  skips nothing and no prompt shows, as the game itself then offers no skip;
  Joel's story and the end credits are the exceptions.
- Speedrun mode: the skips of the truck ride, the elevator ride and Patrol's
  first scene add to the timer the time the skipped part would have counted,
  as Part I's skips do. A skip of Part I's opening cinematic, phone call or
  study, or of Part II's truck ride or Patrol's first scene, also adds the time
  the timer stands still in the fade where the skip lands.
- The settings page is written for Mod Menu Framework 1.3.0: the controller box
  beside the key, the key box outlined in red while it is empty, and the
  prompt's presets in the framework's new form.
- Fixed: in Part II the key and the prompt work where another plugin has hooked
  the same parts of the game's code; after a load to a point before a
  skippable scene, the time its skip adds back is reckoned afresh when the
  scene is reached again; an empty Skip Button setting, or 0, means no skip key
  and writes no line in the log.
- The build script is `build_get_on.bat` (was `build_scene_skipper.bat`).

## Files

| File | Contents |
| --- | --- |
| `lets_get_on_with_it.cpp` | The mod: the scenes it skips, the skip, the prompt, the pause menu's rows and the speedrun timer. |
| `lets_get_on_with_it.rc` | The version resource, and `lets_get_on_with_it.ini` built into the DLL as its default settings. |
| `lets_get_on_with_it.ini` | The settings, with their defaults, the same in both games. |
| `tlou_plugin_sdk.h` | The loader header the mod includes (Endure and Survive 2.0.0's). |
| `build_get_on.bat` | Builds the DLL. |
| `LICENSE` | The MIT License. |
| `The Last of Us - Part 1\Mods\Mod Menu Framework\Mod Menus\lets_get_on_with_it.menupage`, `The Last of Us - Part 2\Mods\Mod Menu Framework\Mod Menus\lets_get_on_with_it.menupage` | The settings page, one for each game; the two are the same. |

The folders `The Last of Us - Part 1` and `The Last of Us - Part 2` are laid
out as their files go into each game's folder.

## Building

From the x64 Native Tools Command Prompt for Visual Studio, which provides
`cl` and `rc`, run `build_get_on.bat` in this folder. It builds
`lets_get_on_with_it.dll` and its map, `lets_get_on_with_it.map`. One DLL
serves both games.

## Installing

Laid out as it goes into the game folder, under a folder of its own in `Mods`:

    Mods\Let's Get On With It\              lets_get_on_with_it.dll
    Mods\Mod Menu Framework\Mod Menus\      lets_get_on_with_it.menupage (that game's page)

Each game's release ZIP holds these files under `Mods`, and is extracted into
that game's folder, the one holding `tlou-i.exe` or `tlou-ii.exe`. It needs
Endure and Survive: Universal Mod Loader 2.0.0 or later in the same game, which
loads it, and Mod Menu Framework 1.3.0 or later for its settings page.

The ZIPs carry no ini. At its first start the mod writes
`lets_get_on_with_it.ini` beside its DLL where it is missing or empty, and adds
any setting it lacks, keeping every value already set, so updating never
resets it.

Updating from Scene Skipper 1.1.0:

1. Update the loader to Endure and Survive: Universal Mod Loader 2.0.0, and the
   framework to Mod Menu Framework 1.3.0, as their READMEs say.
2. Extract the 1.2.0 ZIP into the game's folder. Its DLL goes into a new
   folder, `Mods\Let's Get On With It`.
3. At the next start of the game, the loader carries Scene Skipper's settings
   over: where `lets_get_on_with_it.ini` does not exist yet, it writes it from
   `Mods\Scene Skipper\scene_skipper.ini` under the new names, and gives Let's
   Get On With It the values Mod Menu Framework put aside for Scene Skipper's
   page. It moves `scene_skipper.menupage` out of
   `Mods\Mod Menu Framework\Mod Menus` into `Mods\Scene Skipper`, does not
   start `scene_skipper.dll`, and writes in its log that `Mods\Scene Skipper`
   can be removed.
4. `Mods\Scene Skipper` can then be deleted.

If the old Scene Skipper is started all the same, Let's Get On With It does
nothing, and says so in its log.

Uninstalling is deleting `Mods\Let's Get On With It` and
`Mods\Mod Menu Framework\Mod Menus\lets_get_on_with_it.menupage`. No file of
the game's own is changed.

## What it skips

During any cinematic the game offers Skip Cinematic for, the key goes where the
pause menu's Skip Cinematic goes, and the prompt reads Skip Cinematic. During
the scenes below it goes where the tables say instead, or skips where the game
offers no skip at all.

In The Last of Us Part I:

| During | The key goes to | The prompt reads |
| --- | --- | --- |
| The opening cinematic | Past the phone call after it, to Sarah standing up, where the player first has control | Skip Cinematic |
| The phone call | Sarah standing up | Skip Scene |
| The study scene | The start of the car ride, past the cinematic of the escape from the house | Skip Scene |
| The car ride | After the crash that ends it | Skip Car Ride |
| The prologue's last cinematic | The game's title card at its end | Skip Cinematic |
| The title card and the titles | The 20 years later cinematic | Skip Titles |
| The 20 years later cinematic | The street, where the player takes control | Skip Cinematic |
| The end credits, at the end of the story and of Left Behind, and from Extras | The end of the credits | Skip Credits |

The game's own skip from the prologue's last cinematic, or from the titles,
goes straight to the street; the key passes them one at a time.

In The Last of Us Part II:

| During | The key goes to | The prompt reads |
| --- | --- | --- |
| Prologue: Joel's story, from the Sony and Naughty Dog cards | The start of the horse ride, in one press | Skip Cinematic |
| The Stadium: Abby's truck ride, from her climb into the truck | The ambush at the end of the ride | Skip Truck Ride |
| The Shortcut: Abby's elevator ride, from the moment she steps in | The top, with the elevator stopped and its door shut; Abby then opens the door as after the ride | Skip Elevator Ride |
| Patrol: the first scene, Ellie and Dina on their horses above the town | The start of their ride, whose conversation then plays as it does without the skip | Skip Scene |
| The end credits, at the end of the story and from Extras | The end of the credits | Skip Credits |

At the elevator's landing the ride's lines, its music, the motor's hum and the
shaking of the camera end, and Lev then places the remote on the generator,
with its sound, as at the end of the ride.

The credits can be skipped once they have played for 5 seconds, as the game
waits before it lets them be left, and while the game is not saving; the game
then goes on as at their end.

In Part II, while the game's scripts keep the pause menu from opening, the key
skips nothing and no prompt shows, as the game itself then offers no skip;
Joel's story and the end credits are the exceptions.

The key does nothing while the pause menu, or a menu opened from it, is up.
The key and the controller button act only while the game's window is in
front.

## The pause menu

During the scenes played in-game, where the game offers no skip, the pause
menu shows its Skip Cinematic row with the prompt's words, and Yes in its
confirm box makes the same skip as the key:

- Part I: the phone call and the study scene (SKIP SCENE), and the car ride
  (SKIP CAR RIDE, which asks "Skip the car ride?").
- Part II: the truck ride (SKIP TRUCK RIDE, which asks "Skip the truck
  ride?"), the elevator ride (SKIP ELEVATOR RIDE, which asks "Skip the elevator
  ride?") and Patrol's first scene (SKIP SCENE).

During a cinematic the row and its skip are the game's own, so from Part I's
opening cinematic it goes to the phone call, and from the prologue's last
cinematic or the titles to the street. In Joel's story in Part II the pause
menu keeps the game's own skip.

## The speedrun timer

The game's speedrun timer stops during cinematics but counts the scenes played
in-game. In speedrun mode, a skip that passes over one of these adds to the
timer the time it would still have counted there, so a run reads the same with
skips as without, give or take the player's own pace. These scenes are Part
I's phone call, study scene and car ride, and Part II's truck ride, elevator
ride and Patrol's first scene. The key's skip of Part I's opening cinematic
passes over the phone call, so it adds the phone call's time.

A skip of Part I's opening cinematic, phone call or study, or of Part II's
truck ride or Patrol's first scene, also adds the time the timer stands still
in the fade where the skip lands, which a playthrough without the skip counts.
The car ride's skip adds none: it lands inside the crash's fade, where the
timer stands in play as well.

## Settings

The page, LET'S GET ON WITH IT, is the same in both games:

| Setting | In the ini | Default | What it does |
| --- | --- | --- | --- |
| Enable Let's Get On With It | `enableLetsGetOnWithIt` | ON (`1`) | Turns the mod's skips, its prompt and its pause menu rows on or off. |
| Skip Button | `skipButton`, `skipControllerButton` | F9; no controller button | The key, and optionally a controller button, that make a skip. The page refuses a key the game's own controls use in play, and the key box must hold a key. |
| Show Skip Prompt | `showSkipPrompt` | ON (`1`) | Shows or hides the prompt. Off, the key still skips. |
| Skip Prompt Corner | `skipPromptCorner` | Bottom Left (`3`) | The corner the prompt appears in: Top Left (`1`), Top Right (`2`), Bottom Left (`3`) or Bottom Right (`4`). |
| Skip Prompt Preset | page only | Default | A look for the prompt: Subtle (size 70, opacity 20, duration 5), Default (100, 60, 10) or Prominent (130, 100, Persistent) sets the three settings below together. |
| Skip Prompt Size | `skipPromptSize` | `100` | The prompt's size, as a percentage of its normal size: 50 to 200, in steps of 10. |
| Skip Prompt Opacity | `skipPromptOpacity` | `60` | How opaque the prompt is, as a percentage: 10 to 100, in steps of 5. |
| Skip Prompt Duration | `skipPromptDuration` | `10` | The seconds the prompt stays on screen after it fades in, 0 to 30; at `0` it is never shown, and at `31` (Persistent) it stays for the whole scene. The key still skips after the prompt has gone. |

The other rows can be changed only while Enable Let's Get On With It is ON, and
the prompt's rows only while Show Skip Prompt is ON too. In the ini the key is
kept as Mod Menu Framework keeps every keybind, as its Windows virtual-key code
in hexadecimal, and the controller button by its name; an empty key, or 0,
means no key.

The settings are kept in `lets_get_on_with_it.ini`, and a change, from the
page or in the ini, takes effect while the game runs. The prompt plays no
sound.

## Logs

The mod keeps one log, `Mods\Let's Get On With It\lets_get_on_with_it.log`,
newest line first, at most 1 MB, and writes only failures and errors.
