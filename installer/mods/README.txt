MODS: OTHER VOICES, PICTURES AND MENU WORDS

The Spanish mod needs no file from you: in the game's menu (F1, or MENU on a
touch screen), GAME tab, choose "Spanish mod". It is downloaded, put into this
folder and switched on.

Any other mod: unpack it into this folder, so that it has a folder of its own:

  mods\Some mod\...

Start the game. It uses the first mod it finds. To choose another one or none,
open the menu (F1, or MENU on a touch screen) and set Mod on the GAME tab; the
change shows after the game is started again.

On Android, "Open mods folder" in the same tab opens this folder in the Files
app: unpack the mod there first, then copy its folder here.

Your game files are never changed. You can play online with anyone, whether they
have no mod, the same mod or another one: a mod cannot change anything a fight is
made of. Each player hears and sees their own.


WHAT A MOD CAN HAVE

Mods made for the Xbox version, NTSC (the game this port is made from). The files
may be in folders inside the mod's folder; only their names count.

  *.WPX          sound banks of xbox\AFS01.AFS: the fighters' voices
                 (wpxpl00_voi.wpx is Ryu), the announcer (wpxna_comn.wpx)
  *_NN.wav       one clip of a sound bank as a recording of its own, for example
                 wpxpl00_voi_16.wav for clip 16 of Ryu's bank: 16-bit, mono, 8 to
                 48 kHz. It is heard at its full quality in place of the clip and
                 ends where the clip ends. The sound bank itself is not needed
  *TEX.BIN       pictures of xbox\afs02.afs, for example DM07TEX.BIN
  *POL.BIN       the layout that goes with a picture file: where each word is cut
                 out of the picture and where it is put
  AFS01.AFS      or the whole changed archive: its sound banks are used
  afs02.afs      or the whole changed archive: its pictures are used
  text.txt       menu words, a line each:   EXIT = SALIR
                 words of a fight:          FIRST ATTACK = PRIMER ATAQUE
                 and the messages about saved games, with a | between lines:
                 Press A to save the game|data to the hard disk. = ...
  *.dds, *.png   hi-res pictures, see below
  mod.ini        the name the menu shows:
                     [mod]
                     name = Some mod
                     author = Somebody
                     same_layout = DM00TEX.BIN   (pictures to use online too
                         although a POL.BIN is beside them: every word in
                         them is where the game's own word was)

Every file must have the size of the game's own, and a sound bank also the same
table at its start: the same sounds, each as long as the original. Anything else
is left out. New menu words must fit in the space of the old ones, and keep
codes such as %d. The words of a fight (FIRST ATTACK, GOOD, DANGER, PERFECT,
YOU WIN, VITAL, MAX COMBO ...) may be longer than the game's, as long as all of
them together fit; they have the letters A to Z, digits, ! and the dot. Online the menus keep the game's own words and layouts, and a
voice or picture file that changes more than the sounds themselves, or the pixels
and colours, is not used (the lengths, speeds and sizes must stay). The
newest log in the data\logs folder says what was used and what was left out, on
the lines that start with [MODS].

HI-RES PICTURES

The hi-res texture pack does not know a picture that a mod changed, so such a
picture is shown at the mod's own resolution, unless the mod brings a hi-res one.
Those are .dds or .png files anywhere in the mod's folder, named as in the
texture pack: two codes that the game works out from the changed picture, then
any name. PCs read .dds files in BC7, Android devices in ASTC, so a mod with
hi-res pictures comes in two packs: take the one for your device. With the wrong
one the game runs the same, but shows the mod's pictures at normal resolution.
