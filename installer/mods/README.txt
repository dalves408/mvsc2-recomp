MODS: OTHER VOICES, PICTURES AND MENU WORDS

Unpack a mod into this folder, so that it has a folder of its own:

  mods\Some mod\...

Start the game. It uses the first mod it finds. To choose another one or none,
open the menu (F1, or MENU on a touch screen) and set Mod on the GAME tab; the
change shows after the game is started again.

On Android, "Open mods folder" in the same tab opens this folder in the Files
app: unpack the mod there first, then copy its folder here.

Your game files are never changed. You can play online with anyone, whether they
have the mod or not: a mod cannot change anything a fight is made of.


WHAT A MOD CAN HAVE

Mods made for the Xbox version, NTSC (the game this port is made from). The files
may be in folders inside the mod's folder; only their names count.

  *.WPX          sound banks of xbox\AFS01.AFS: the fighters' voices
                 (wpxpl00_voi.wpx is Ryu), the announcer (wpxna_comn.wpx)
  *TEX.BIN       pictures of xbox\afs02.afs, for example DM07TEX.BIN
  AFS01.AFS      or the whole changed archive: its sound banks are used
  afs02.afs      or the whole changed archive: its pictures are used
  text.txt       menu words, a line each:   EXIT = SALIR
  mod.ini        the name the menu shows:
                     [mod]
                     name = Some mod
                     author = Somebody

Every file must have the size of the game's own, and a sound bank also the same
table at its start: the same sounds, each as long as the original. Anything else
is left out. New menu words must fit in the space of the old ones, and keep
codes such as %d. Online the menus keep the game's own words. The newest log in
the data\logs folder says what was used and what was left out, on the lines that
start with [MODS].

A mod replaces the game's own pictures, not the hi-res ones, so a picture that a
mod changes is shown at the mod's own resolution.
