MUSIC
=====

Put your own songs in this folder to play them in place of the game's music: remixes, covers, anything.

  - Formats: .ogg, .mp3, .wav (any sample rate, mono or stereo), or .adx.
  - Name each file after the track it replaces, for example  menu.ogg  or  stage_01.mp3.
  - Start the game. Your songs play from then on; delete or rename a file to get the game's track back.
  - The first start after you add or change a song takes a little longer while it is converted. The converted songs
    are kept in data\music_cache, so later starts take no extra time.

WHICH NAME TO USE

Open the F1 menu while a track plays: the red strip at the top says which one it is, for example MUSIC: STAGE_05.
It adds (YOURS) when your song is playing.

  STAGES (each stage keeps the same music in its day and night or snow versions)

  stage_01          Airship (the flying ship deck, day and night)
  stage_02          Desert (canyon and cacti, sunset and day)
  stage_03          Factory (the steel mill)
  stage_04          Carnival (the giant clown face, day and night)
  stage_05          Cave (the crystal cave and the lava cave)
  stage_06          Garden (the pink stage with the red bridge)
  stage_07          Clock Tower (day and snow)
  stage_08          River raft (and the ice field)
  stage_09          Castle (the stone stairs between the pillars)
  stage_10          not heard in the normal stages; most likely the final boss (Abyss)
  stage_11          not heard in the normal stages; most likely the final boss (Abyss)
  stage_12          Training stage (the green grid)

  SCREENS AND JINGLES

  capcom_logo       the Capcom logo when the game starts
  opening           the opening movie
  menu              the main menu and the option screens
  select            character select
  new_challenger    "Here comes a new challenger" (a second player joins)
  win               the win screen after a fight
  continue          the continue countdown
  game_over         game over
  ranking           the ranking (high score) screen
  credits           the staff credits after the ending
  track_23          a track the game does not name

The game's own names for the tracks work too (ADX_MENU, ADX_S000 and so on).

LOOPING

A song loops when the track it replaces loops (most do; the jingles, the opening and the credits do not). By default
it loops from its start. For a song with an intro, set where the loop starts in music.ini in this folder:

  [stage_01]
  loop_start = 12.5     ; seconds: the loop runs from here to the end
  loop_end = 95         ; seconds: the song is cut here (optional)
  loop = off            ; on or off, to change whether it loops (optional)
  volume = 80           ; percent, default 100 (optional)

An .ogg file's LOOPSTART and LOOPLENGTH (or LOOPEND) tags, as game music rips often have, are used when music.ini
does not set a loop.

If a song doesn't play, the game's log (data\logs) has a [MUSIC] line saying why.
