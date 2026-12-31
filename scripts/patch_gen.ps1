# Post-regen patches to the generated code (src/recomp/gen is gitignored, so they are re-applied here).
# Idempotent; P0 always, P1 only with -DpcGuard. Run after scripts\regen.ps1 (regen.ps1 calls it).
param([switch]$DpcGuard, [switch]$Hoplat)
$ErrorActionPreference = 'Stop'
$enc = New-Object System.Text.UTF8Encoding($false)
function Edit-Sub($name, $marker, [scriptblock]$edit) {
  $f = Get-ChildItem (Join-Path $PSScriptRoot '..\src\recomp\gen\recomp_*.c') | Where-Object { Select-String -Path $_.FullName -Pattern "void $name\(void\)" -Quiet }
  if (-not $f) { throw "$name not found in generated code" }
  $c = [IO.File]::ReadAllText($f.FullName)
  if ($c.Contains($marker)) { "$name : already patched ($marker)"; return }
  $c = & $edit $c
  [IO.File]::WriteAllText($f.FullName, $c, $enc)
  "$name : patched in $($f.Name)"
}
function Sub1($c, $re, $rep, $what) {
  $m = [regex]::Matches($c, $re)
  if ($m.Count -ne 1) { throw "anchor '$what' matched $($m.Count) times, expected 1" }
  return [regex]::Replace($c, $re, $rep)
}
# The music library's lock (src/recomp_manual.c, mvc2_adx_lock): the library's three threads kept apart, which the console's
# one CPU did by priority. The whole of these runs under it: the tick, the library's two lock callbacks (sub_001FFF10 and
# sub_001FFF50: sub_00204F00/F20 and four more functions call them, so they are where every way in passes) and a ring's own.
# sub_00200EF0/F10 only take and give it when their own count (0x593C3C) is at 0, so they take it before they look.
foreach ($w in @(
    @('sub_001FF8C0', 'mvc2_adx_lock(); ', ' mvc2_adx_unlock();'),
    @('sub_00200EF0', 'mvc2_adx_lock(); ', ''), @('sub_00200F10', '', ' mvc2_adx_unlock();'),
    @('sub_001FFF10', 'mvc2_adx_lock(); ', ''), @('sub_001FFF50', '', ' mvc2_adx_unlock();'),
    @('sub_00208140', 'mvc2_adx_lock(); ', ''), @('sub_00208160', '', ' mvc2_adx_unlock();'))) {
  $n = $w[0]; $pre = $w[1]; $post = $w[2]
  Edit-Sub $n "${n}_mvc2_orig" {
    param($c)
    return (Sub1 $c "(?s)void $n\(void\)(\r?\n\{.*?\r?\n\}\r?\n)" ("static void ${n}_mvc2_orig(void)" + '$1' + "/* mvc2: the music library's lock */`nvoid $n(void)`n{`n    extern void mvc2_adx_lock(void), mvc2_adx_unlock(void);`n    (void)mvc2_adx_lock; (void)mvc2_adx_unlock;`n    ${pre}${n}_mvc2_orig();${post}`n}`n") "$n whole")
  }
}
# KickOff hook (src/recomp_manual.c, recomp_kick_fast): direct calls bypass recomp_lookup_manual, so sub_002893C0 asks the override itself.
# Was a silent regex in regen.ps1 with {4} header lines; the generator emits 3, so the hook was NOT applied after a regen.
Edit-Sub 'sub_002893C0' 'recomp_kick_fast' {
  param($c)
  return (Sub1 $c '(void sub_002893C0\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3}    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern int recomp_kick_fast(void); if (recomp_kick_fast()) return; }' + "`n") 'kick_fast')
}
# Flip drain (src/recomp_manual.c, mvc2_kick_put): right after KickOff writes DMA_PUT, a segment ending a frame waits until the
# executor has drawn it, so the title cannot rewrite sprite tile pages that are still queued (Ryu's Shinku Hadoken tiling).
Edit-Sub 'sub_002893C0' 'mvc2_kick_put' {
  param($c)
  return (Sub1 $c '(loc_0028940C: ;\r?\n(?:[^\r\n]*\r?\n){4}    MEM32\(eax \+ 0x40\) = edx;\r?\n)' ('$1    { extern void mvc2_kick_put(uint32_t, uint32_t); mvc2_kick_put(eax, edx); }' + "`n") 'kick_put')
}
# KickOff flush wait (src/recomp_manual.c, mvc2_kick_flush_wait): yields while the flush bit is set, instead of the bare loop.
Edit-Sub 'sub_002893C0' 'mvc2_kick_flush_wait' {
  param($c)
  return (Sub1 $c '(loc_00289400: ;(\r?\n))' ('$1    { extern void mvc2_kick_flush_wait(uint32_t); mvc2_kick_flush_wait(eax); }$2') 'flush_wait')
}
# The same wait stands alone (sub_00289390: before D3D waits for a fence, and in sub_0028E*) and in a second kick (sub_002894A0):
# bare loops there kept the game thread's core at full speed until the pushbuffer thread came round. From the CvS2 port.
Edit-Sub 'sub_002894A0' '/* mvc2: the lone kick waits */' {
  param($c)
  $re = '(loc_[0-9A-F]{8}: ;\r?\n)(?=    _fa = \(uint32_t\)\(MEM32\(eax \+ 0x100410\)\) & 0xFFFFFFFFu; _fb = \(uint32_t\)\(0x10000\))'
  $n = [regex]::Matches($c, $re).Count
  if ($n -ne 2) { throw "lone kick waits: $n places, expected 2" }
  return [regex]::Replace($c, $re, '$1    { extern void mvc2_kick_flush_wait(uint32_t); mvc2_kick_flush_wait(eax); } /* mvc2: the lone kick waits */' + "`n")
}
# D3D's wait for a fence (src/recomp_manual.c, mvc2_fence_wait): yields, and does not wait for ever for one that is lost.
Edit-Sub 'sub_002895C0' 'mvc2_fence_wait' {
  param($c)
  return (Sub1 $c '(loc_002896B0: ;\r?\n)' ('$1    { extern void mvc2_fence_wait(uint32_t, uint32_t); mvc2_fence_wait(esi, edi); }' + "`n") 'fence wait')
}
# DrawVerticesUP probe (src/recomp_manual.c, mvc2_dvup_probe): logs who draws what while the frame-trace flag exists.
Edit-Sub 'sub_002870F0' 'mvc2_dvup_probe' {
  param($c)
  return (Sub1 $c '(void sub_002870F0\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3,6}?    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern void mvc2_dvup_probe(void); mvc2_dvup_probe(); }' + "`n") 'dvup')
}
# Sprite renderer probe (src/recomp_manual.c, mvc2_spr_probe): arguments of the cell layout for each sprite, while the flag exists.
Edit-Sub 'sub_001F6FD0' 'mvc2_spr_probe' {
  param($c)
  return (Sub1 $c '(void sub_001F6FD0\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3,6}?    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern void mvc2_spr_probe(void); mvc2_spr_probe(); }' + "`n") 'spr')
}
# Sprite object probe (src/recomp_manual.c, mvc2_obj_probe): each drawn sprite object's position/scale/frame in draw order.
Edit-Sub 'sub_0004EDE0' 'mvc2_obj_probe' {
  param($c)
  return (Sub1 $c '(void sub_0004EDE0\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3,6}?    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern void mvc2_obj_probe(void); mvc2_obj_probe(); }' + "`n") 'obj')
}
# Object-list insert probe (src/recomp_manual.c, mvc2_list_probe): head/tail inserts, RECOMP_OBJ_SPAWNLOG=1.
Edit-Sub 'sub_001E2830' 'mvc2_list_probe(0)' {
  param($c)
  return (Sub1 $c '(void sub_001E2830\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3,6}?    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern void mvc2_list_probe(int); mvc2_list_probe(0); }' + "`n") 'list head')
}
Edit-Sub 'sub_001E2890' 'mvc2_list_probe(1)' {
  param($c)
  return (Sub1 $c '(void sub_001E2890\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3,6}?    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern void mvc2_list_probe(int); mvc2_list_probe(1); }' + "`n") 'list tail')
}
# Tile-cache probe (src/recomp_manual.c, mvc2_tile_probe): cell key / slot / hit after the lookup in the sprite renderer.
Edit-Sub 'sub_001F6FD0' 'mvc2_tile_probe' {
  param($c)
  return (Sub1 $c '(loc_001F7242: ;\r?\n)' ('$1    { extern void mvc2_tile_probe(uint32_t); mvc2_tile_probe(eax); }' + "`n") 'tile')
}
# Animation-setter probe (src/recomp_manual.c, mvc2_anim_probe), RECOMP_OBJ_SPAWNLOG=1.
Edit-Sub 'sub_0004F1A0' 'mvc2_anim_probe(0)' {
  param($c)
  return (Sub1 $c '(void sub_0004F1A0\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3,6}?    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern void mvc2_anim_probe(int); mvc2_anim_probe(0); }' + "`n") 'anim3')
}
Edit-Sub 'sub_0004F280' 'mvc2_anim_probe(1)' {
  param($c)
  return (Sub1 $c '(void sub_0004F280\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3,6}?    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern void mvc2_anim_probe(int); mvc2_anim_probe(1); }' + "`n") 'anim4')
}

# "Unlock everything" (src/mvc2_unlocks.c, settings.ini [game] unlock_all). The player's own unlocks are kept: they are
# read after the game sets its defaults (sub_001DEBA0, no save yet) and after it loads the save (sub_001E04D0 calls the
# loader sub_001DFB40), everything is then switched on in memory, and the save writer (sub_001E06B0) gets the player's
# own values back just before it computes the save's checksums.
Edit-Sub 'sub_001DEBA0' 'mvc2_unlocks_after_load' {
  param($c)
  return (Sub1 $c '(    MEM8\(0x5FA260\) = LO8\(ebx\);\r?\n)(    POP32\(esp, ebx\);\r?\n    esp \+= 4; return;)' ('$1    { extern void mvc2_unlocks_after_load(void); mvc2_unlocks_after_load(); }' + "`n" + '$2') 'unlocks defaults')
}
Edit-Sub 'sub_001E04D0' 'mvc2_unlocks_after_load' {
  param($c)
  return (Sub1 $c '(    PUSH32\(esp, 0x001E0695u\); RECOMP_ABI_CALL\(0x001DFB40u, sub_001DFB40\); /\* call 0x001DFB40 \*/\r?\n)' ('$1    { extern void mvc2_unlocks_after_load(void); mvc2_unlocks_after_load(); }' + "`n") 'unlocks load')
}
# VIBRATE kept between runs (src/mvc2_vibrate.c, settings.ini [input] vibrate): put back right after the Unlock
# everything hooks above, and remembered whenever the game packs its Button Config flags (sub_001DC3D0).
Edit-Sub 'sub_001DEBA0' 'mvc2_vibrate_after_load' {
  param($c)
  return (Sub1 $c '(    \{ extern void mvc2_unlocks_after_load\(void\); mvc2_unlocks_after_load\(\); \}\r?\n)' ('$1    { extern void mvc2_vibrate_after_load(void); mvc2_vibrate_after_load(); }' + "`n") 'vibrate defaults')
}
Edit-Sub 'sub_001E04D0' 'mvc2_vibrate_after_load' {
  param($c)
  return (Sub1 $c '(    \{ extern void mvc2_unlocks_after_load\(void\); mvc2_unlocks_after_load\(\); \}\r?\n)' ('$1    { extern void mvc2_vibrate_after_load(void); mvc2_vibrate_after_load(); }' + "`n") 'vibrate load')
}
Edit-Sub 'sub_001DC3D0' 'mvc2_vibrate_packed' {
  param($c)
  return (Sub1 $c '(loc_001DC489: ;\r?\n)' ('$1    { extern void mvc2_vibrate_packed(void); mvc2_vibrate_packed(); }' + "`n") 'vibrate pack')
}
Edit-Sub 'sub_001E06B0' 'mvc2_unlocks_before_save' {
  param($c)
  return (Sub1 $c '(loc_001E0CA2: ;\r?\n)' ('$1    { extern void mvc2_unlocks_before_save(void); mvc2_unlocks_before_save(); }' + "`n") 'unlocks save')
}

# Netplay (src/mvc2_netplay.c, docs/ROLLBACK_NETPLAY.md). The main loop's frame call goes through mvc2_net_run_frame, which
# may run several frames (a rollback); the pad poll hands the raw pad entries to mvc2_net_pad_hook as soon as XInput has
# filled them; D3D's BlockUntilVerticalBlank returns at once while frames are re-simulated. With netplay off these are a
# plain call, a return and a test.
Edit-Sub 'sub_001F5D60' 'mvc2_net_run_frame' {
  param($c)
  return (Sub1 $c '    PUSH32\(esp, 0x001F5D7Au\); RECOMP_ABI_CALL\(0x0004A9E0u, sub_0004A9E0\);' '    { extern void mvc2_net_run_frame(void); mvc2_net_run_frame(); } /* mvc2: netplay frame driver, calls sub_0004A9E0 */' 'net frame')
}
Edit-Sub 'sub_001EC1F0' 'mvc2_net_pad_hook' {
  param($c)
  return (Sub1 $c '(    PUSH32\(esp, 0x001EC1FAu\); RECOMP_ABI_CALL\(0x001F6570u, sub_001F6570\);[^\r\n]*\r?\n)' ('$1    { extern void mvc2_net_pad_hook(void); mvc2_net_pad_hook(); }' + "`n") 'net pad')
}
Edit-Sub 'sub_00285ED0' 'mvc2_net_fast' {
  param($c)
  return (Sub1 $c '(loc_00285ED0: ;\r?\n)' ('$1    { extern int mvc2_net_fast(void); if (mvc2_net_fast()) { esp += 4; return; } } /* mvc2: no vblank wait while re-simulating */' + "`n") 'net vblank')
}
# A frame that took a little longer than a blank slept through the whole next one: on a slow device it goes straight on.
Edit-Sub 'sub_00285ED0' 'mvc2_vblank_missed' {
  param($c)
  return (Sub1 $c '(/\* mvc2: no vblank wait while re-simulating \*/\r?\n)' ('$1    { extern int mvc2_vblank_missed(void); if (mvc2_vblank_missed()) { esp += 4; return; } } /* mvc2: a blank passed while the frame was made */' + "`n") 'late vblank')
}
# D3D's vertical blank routine acknowledges the interrupt and spins until the chip shows it gone. The chip does that at the
# write; here another thread had to run first, often on this same core: 1.6 ms of every frame lost. Now done at the write.
Edit-Sub 'sub_0028E6B0' 'xbox_VblankAckNow' {
  param($c)
  return (Sub1 $c '(    MEM32\(edi \+ 0x600100\) = ecx;\r?\n)' ('$1    { extern int xbox_VblankAckNow(void); xbox_VblankAckNow(); } /* mvc2: the ack takes effect at once */' + "`n") 'vblank ack')
}
# DirectSound's interrupt routine (sub_002B6FF1) takes the chip's notice that a voice ended and looks the sound up in its
# table. On the console it runs the moment the notice is there. Here it can come after the game has let the sound go: the
# entry is empty, and voice 0 passed the checks below with it (they read address 0) and crashed.
Edit-Sub 'sub_002B6FF1' 'mvc2_voice_gone' {
  param($c)
  return (Sub1 $c '(    ecx = MEM32\(ecx \+ eax \* 4 \+ 0x2C0\);\r?\n)' ('$1    if (!ecx) { extern void mvc2_voice_gone(uint32_t); mvc2_voice_gone(eax); esp += 8; return; } /* mvc2: the sound is gone */' + "`n") 'voice gone')
}
# D3D KickOff (sub_002893C0) asks for a write-combine flush (NV2A 0x100410 bit 16) and spins until the GPU thread
# clears it, which it does between commands. A re-simulated frame's draws are skipped, so its kickoffs need not wait.
Edit-Sub 'sub_002893C0' 'no flush wait while re-simulating' {
  param($c)
  return (Sub1 $c '(    MEM32\(eax \+ 0x100410\) = ecx;\r?\n)(    goto loc_00289400;)' ('$1    { extern int mvc2_net_fast(void); if (mvc2_net_fast()) MEM32(eax + 0x100410) = ecx & ~0x10000u; } /* mvc2: no flush wait while re-simulating */' + "`n" + '$2') 'net kick flush')
}
# Sound command push (sub_001F03E0, eax = a 16-byte command): the game's sound layer (sub_0009A350..sub_0009B840) queues
# its requests at 0x38EE00 for the sound engine's thread. A re-simulated frame pushes again what its first run already
# sent, so mvc2_net_snd_push() drops those (the function always returns 0).
Edit-Sub 'sub_001F03E0' 'mvc2_net_snd_push' {
  param($c)
  return (Sub1 $c '(loc_001F03E0: ;\r?\n)' ('$1    { extern int mvc2_net_snd_push(uint32_t); if (mvc2_net_snd_push(eax)) { eax = 0; esp += 4; return; } } /* mvc2: a sound the first run of this frame already sent */' + "`n") 'net sound push')
}
# P1 (opt-in, -DpcGuard): the cancel DPC (sub_002C6908) must survive "the request already retired".
# The title cancels a synchronous request that is merely LATE (50 ms timeout); the request lives on the
# caller's stack and the same address is queued again, and the walk for its TD runs into the dummy tail TD.
# P0: XpCancelRequest (sub_002C4F12) must not queue a request that has already COMPLETED ([req+0x22]&8).
# Completion unlinks a request from the cancel list only when bit 0 is already set, so a request that completes between the title's 50 ms timeout
# and this call would be pushed on the list after completion; the caller then returns and the node is a dead stack frame.
Edit-Sub 'sub_002C4F12' 'mvc2_cancel_completed' {
  param($c)
  return (Sub1 $c '(loc_002C4F3A: ;\r?\n)(    SET_LO16\(eax, MEM16\(esi \+ 0x22\)\);)' ('$1    extern int mvc2_p0_off(void); { extern void mvc2_cancel_seen(uint32_t, uint32_t); mvc2_cancel_seen(esi, MEM8(esi + 0x22)); }' + "`n" + '    if ((MEM8(esi + 0x22) & 8) && !mvc2_p0_off()) { extern void mvc2_cancel_completed(uint32_t); mvc2_cancel_completed(esi); goto loc_002C4FB4; } /* mvc2: already completed */' + "`n" + '$2') 'p0 completed')
}
# Netplay read-status wait (src/mvc2_netplay.c, mvc2_net_read_poll): the loader channels (sub_000196F0) poll an
# asynchronous read's status once a frame; in a netplay session a read still in flight is waited for, so both PCs
# see it finish on the same frame.
Edit-Sub 'sub_001FEBE0' 'mvc2_net_read_poll' {
  param($c)
  return (Sub1 $c '(void sub_001FEBE0\(void\)\r?\n\{\r?\n(?:[^\r\n]*\r?\n){3,6}?    \(void\)_fa; \(void\)_fb; \(void\)_fas; \(void\)_fbs;\r?\n)' ('$1    { extern void mvc2_net_read_poll(uint32_t); mvc2_net_read_poll(MEM32(esp + 4)); }' + "`n") 'read poll')
}
# Where rumble goes out (src/mvc2_vibrate.c, mvc2_vibrate_out): sub_001F61A0(pad, big motor, small motor). In an online
# match only this PC's player's, to its own pad, and only with its own setting on.
Edit-Sub 'sub_001F61A0' 'mvc2_vibrate_out' {
  param($c)
  return (Sub1 $c '(loc_001F61A0: ;\r?\n)' ('$1    { extern int mvc2_vibrate_out(uint32_t); int p_ = mvc2_vibrate_out(MEM32(esp + 4)); if (p_ < 0) { esp += 4; return; } MEM32(esp + 4) = (uint32_t)p_; } /* mvc2: online, to its own pad */' + "`n") 'rumble out')
}
# The sound loader's wait for the music (src/mvc2_netplay.c, mvc2_net_music_ready): a sound bank is not read while the
# music is being prepared (sub_001E7540), which takes as many frames as the PC needs. In a netplay session it is not waited
# for, so the load, and what the menus do after it, falls on the same frame on every PC.
Edit-Sub 'sub_001E7540' 'mvc2_net_music_ready' {
  param($c)
  return (Sub1 $c '(loc_001E7540: ;\r?\n)' ('$1    { extern int mvc2_net_music_ready(void); int r_ = mvc2_net_music_ready(); if (r_ >= 0) { eax = (uint32_t)r_; esp += 4; return; } } /* mvc2: not by the music in netplay */' + "`n") 'music ready')
}
# The clock (src/mvc2_netplay.c, mvc2_net_local_time): the Clock tower stages set their clock's hands from the local time
# (sub_001EC420, the game's one GetLocalTime). In a netplay session two PCs' clocks differ by a second or so, and the
# hands then differ in the state the two compare; there the time comes from the frame being run.
Edit-Sub 'sub_001EC420' 'mvc2_net_local_time' {
  param($c)
  return (Sub1 $c '    PUSH32\(esp, 0x001EC42Du\); RECOMP_ABI_CALL\(0x0020D465u, sub_0020D465\);[^\r\n]*' '    { extern void mvc2_net_local_time(void); mvc2_net_local_time(); } /* mvc2: GetLocalTime, from the frame in netplay */' 'local time')
}
# The pause menu in a session (src/mvc2_netplay.c, pause_rule): closing it (Continue or Start: sub_001DBE80) waits for the
# 3 seconds counted on both screens. Its items (sub_001DDF60) are CONTINUE and BUTTON CONFIG only: COMMAND LIST and MODE
# MENU (the way out of the match) are neither drawn nor reached by the cursor, and do nothing.
Edit-Sub 'sub_001DBE80' 'mvc2_net_pause_close' {
  param($c)
  return (Sub1 $c '(loc_001DBE80: ;\r?\n)' ('$1    { extern int mvc2_net_pause_close(void); if (mvc2_net_pause_close()) { esp += 4; return; } } /* mvc2: netplay counts to 3 first */' + "`n") 'pause close')
}
Edit-Sub 'sub_001DDF60' 'mvc2_net_no_mode_menu' {
  param($c)
  return (Sub1 $c '(loc_001DE05D: ;\r?\n)' ('$1    { extern int mvc2_net_no_mode_menu(void); if (mvc2_net_no_mode_menu()) goto loc_001DE064; } /* mvc2: not out of a netplay match */' + "`n") 'mode menu')
}
Edit-Sub 'sub_001DDF60' 'mvc2: two items in netplay' {
  param($c)
  $c = Sub1 $c '(loc_001DDFB7: ;\r?\n)' ('$1    { extern int mvc2_net_no_mode_menu(void); if (eax >= 2 && eax <= 3 && mvc2_net_no_mode_menu()) eax = eax == 3 ? 1 : 0; } /* mvc2: two items in netplay */' + "`n") 'pause cursor'
  $c = Sub1 $c '(    esi = 0x2D3F43;\r?\n    edi = 4;\r?\n)' ('$1    { extern int mvc2_net_no_mode_menu(void); if (mvc2_net_no_mode_menu()) edi = 2; }' + "`n") 'pause items'
  return (Sub1 $c '(loc_001DE034: ;\r?\n)' ('$1    { extern int mvc2_net_no_mode_menu(void); if (mvc2_net_no_mode_menu()) goto loc_001DE064; }' + "`n") 'command list')
}
# MODE SELECT (src/mvc2_netplay.c, mvc2_net_mode_normal): after the third pick (sub_00170B10) the game asks Normal or Easy,
# except in two modes; a netplay session takes their way, with both players on Normal.
Edit-Sub 'sub_00170B10' 'mvc2_net_mode_normal' {
  param($c)
  return (Sub1 $c '(loc_00170B91: ;\r?\n)' ('$1    { extern int mvc2_net_mode_normal(uint32_t); if (mvc2_net_mode_normal(eax)) goto loc_00170BBD; } /* mvc2: always Normal in netplay */' + "`n") 'mode select')
}
# The same character twice on a team (src/mvc2_netplay.c, mvc2_net_no_repeats): the select screens allow it (0x5C9DCD = 1)
# once every character is unlocked, which a room's games are. In a netplay session it stays off: a picked character leaves
# that player's list, and the cursor passes over it.
foreach ($f in 'sub_0016E2B0', 'sub_0016FD40') {
Edit-Sub $f 'mvc2_net_no_repeats' {
  param($c)
  return (Sub1 $c '    MEM8\(0x5C9DCD\) = 1;\r?\n' ('    { extern int mvc2_net_no_repeats(void); MEM8(0x5C9DCD) = mvc2_net_no_repeats() ? 0 : 1; } /* mvc2: no repeats in netplay */' + "`n") 'no repeats')
}
}
# The save screens' timer (sub_001E72A0, through sub_001EC470: GetTickCount, used for nothing else): the boot's "checking
# the save" message stays up 3.2 s by the clock. In a netplay session it counts frames, so it ends on the same frame on
# every PC, whatever its speed, and in the fast walk to the character select (src/mvc2_netplay.c, mvc2_net_ticks).
Edit-Sub 'sub_001EC470' 'mvc2_net_ticks' {
  param($c)
  return (Sub1 $c '(loc_001EC470: ;\r?\n)' ('$1    { extern int mvc2_net_ticks(uint32_t *); uint32_t t_; if (mvc2_net_ticks(&t_)) { eax = t_; esp += 4; return; } } /* mvc2: the time by frames in netplay */' + "`n") 'net ticks')
}
# Arcade rules (src/mvc2_rules.c): the console's own code runs unless the setting asks for
# another version (mvc2_fight_rules: 1 arcade, 2 US Dreamcast; mvc2_arcade_rules: arcade only). The markers carry the function's name,
# because several functions share a file.
Edit-Sub 'sub_00138BC0' 'arcade rules: Juggernaut' {
  param($c)
  return (Sub1 $c '(?<=edi = edx \+ 0x2B8;\r?\n)    MEM8\(edx \+ 0x219\) = 0;(?=\r?\n)' '    { extern int mvc2_fight_rules(void); if (!mvc2_fight_rules()) MEM8(edx + 0x219) = 0; } /* arcade rules: Juggernaut keeps his power-up */' 'juggernaut')
}
Edit-Sub 'sub_0009E5D0' 'arcade rules: super freeze' {
  param($c)
  $c = Sub1 $c '(loc_0009E5D0: ;\r?\n)' ('$1    { extern int mvc2_fight_rules(void); if (mvc2_fight_rules()) { PUSH32(esp, 0x0009E706u); RECOMP_ABI_CALL(0x0009E530u, sub_0009E530); MEM8(0x5F8EC6) = LO8(eax); } } /* arcade rules: super freeze counted first */' + "`n") 'freeze first'
  return (Sub1 $c '(loc_0009E701: ;\r?\n)' ('$1    { extern int mvc2_fight_rules(void); if (mvc2_fight_rules()) { SET_LO8(eax, MEM8(0x5F8EC6)); goto loc_0009E706; } }' + "`n") 'freeze last')
}
Edit-Sub 'sub_00058C40' 'arcade rules: stage edge' {
  param($c)
  $edge = '(extern_arcade() ? 35.0f : MEMF(0x2CFD48))'.Replace('extern_arcade', 'mvc2_fight_rules')
  $part = '(mvc2_fight_rules() ? 0.0f : MEMF(0x2CDDF0))'
  $m = [regex]::Match($c, '(?s)void sub_00058C40\(void\).*?\n\}\r?\n')
  $f = $m.Value
  if ([regex]::Matches($f, 'MEMF\(0x2CFD48\)').Count -ne 2 -or [regex]::Matches($f, 'MEMF\(0x2CDDF0\)').Count -ne 2) { throw 'stage edge anchors' }
  $f = $f.Replace('MEMF(0x2CFD48)', $edge).Replace('MEMF(0x2CDDF0)', $part)
  return $c.Substring(0, $m.Index) + "extern int mvc2_fight_rules(void); /* arcade rules: stage edge */`n" + $f + $c.Substring($m.Index + $m.Length)
}
Edit-Sub 'sub_000566B0' 'arcade rules: Servbot' {
  param($c)
  return (Sub1 $c '(loc_0005687C: ;\r?\n)' ('$1    { extern int mvc2_fight_rules(void); if (mvc2_fight_rules()) goto loc_00056ABB; } /* arcade rules: Servbot reads his buttons in hit stop */' + "`n") 'servbot')
}
# Captain Commando's kick throw counts button presses for 120 frames on the US Dreamcast disc, 60 on the console. The arcade has
# no limit, which drains a whole life bar: "Arcade" keeps the console's 60.
Edit-Sub 'sub_00163ED0' 'fight rules: kick throw' {
  param($c)
  $m = [regex]::Match($c, '(?s)void sub_00163ED0\(void\)\r?\n\{.*?\n\}\r?\n')
  $f = Sub1 $m.Value '    MEM16\(esi \+ 0x1E\) = 0x3C;' '    { extern int mvc2_fight_rules(void); MEM16(esi + 0x1E) = mvc2_fight_rules() == 2 ? 120 : 0x3C; } /* fight rules: kick throw */' 'kick throw'
  return $c.Substring(0, $m.Index) + $f + $c.Substring($m.Index + $m.Length)
}
# The later Dreamcast discs' changes, which the console version has and the arcade does not. $re: the function's lines to guard,
# $n how many there must be. The text is matched inside the one function.
function Edit-Lines($c, $name, $re, $n, [scriptblock]$with) {
  $m = [regex]::Match($c, "(?s)void $name\(void\)\r?\n\{.*?\n\}\r?\n")
  $f = $m.Value
  $k = [regex]::Matches($f, $re).Count
  if ($k -ne $n) { throw "arcade rules, ${name}: matched $k lines, expected $n" }
  $f = [regex]::Replace($f, $re, [Text.RegularExpressions.MatchEvaluator]$with)
  return $c.Substring(0, $m.Index) + $f + $c.Substring($m.Index + $m.Length)
}
$own = '(?m)^    (?=(?:MEM8\(esi \+ 0x1B5\)|MEM16\(esi \+ 0x1C0\)|MEM8\(esi \+ 0x1B2\)|MEM32\(esi \+ 0x1D8\)) = |\{ uint32_t _o = recomp_rmw_add16\()'
foreach ($w in @(@('sub_000FA580', 5, 'Cable, Hyper Viper Beam'), @('sub_000FA710', 7, 'Cable, Psimitar'), @('sub_000FA7E0', 7, 'Cable, Viper Beam'),
    @('sub_000FA930', 7, 'Cable, Crackdown'), @('sub_0014A9B0', 5, 'Omega Red, Omega Destroyer'))) {
  $n = $w[0]; $k = $w[1]; $t = $w[2]
  Edit-Sub $n "arcade rules: $t" {
    param($c)
    $c = Edit-Lines $c $n $own $k { param($m) '    if (!mvc2_arcade_rules()) ' }
    return (Sub1 $c "(?m)^(?=void $n\(void\)\r?$)" "extern int mvc2_arcade_rules(void); /* arcade rules: $t starts with the attack before it */`n" "$t head")
  }
}
Edit-Sub 'sub_000F9500' 'arcade rules: Crackdown' {
  param($c)
  return (Sub1 $c '(loc_000F9547: ;\r?\n)' ('$1    { extern int mvc2_arcade_rules(void); if (mvc2_arcade_rules()) { MEM8(esi + 0x1B5) = MEM8(esi + 0x1B7) ? 0x4B : 0x33; MEM16(esi + 0x1C0) = 0; MEM8(esi + 0x1B2) = 0; MEM32(esi + 0x1D8) = 0; MEM16(MEM32(0x5C9FB8) + ZX8(MEM8(esi + 2)) * 2 + 0x7C) += 1; } } /* arcade rules: Crackdown sets its attack as the rush starts */' + "`n") 'crackdown rush')
}
Edit-Sub 'sub_0009D5B0' 'arcade rules: hit pause' {
  param($c)
  return (Sub1 $c '(?m)^    MEM8\(ecx \+ 0x1B4\) = LO8\(ebx\);' '    { extern int mvc2_arcade_rules(void); if (!mvc2_arcade_rules()) MEM8(ecx + 0x1B4) = LO8(ebx); } /* arcade rules: hit pause of an object that is hit */' 'object hit pause')
}
# Sakura's called hypers keep the strength of the attack before them. Guile's keep it too, but never the 2 that a snapback
# with the second partner leaves: that leaves his blades on the screen for good.
foreach ($w in @(@('sub_0011BA80', 'esi', 4, 'Sakura, delayed hyper', ''), @('sub_0011FAC0', 'eax', 1, 'Sakura, team hyper', ''),
    @('sub_000A7A20', 'esi', 1, 'Guile, Somersault Strike', ' || MEM8(esi + 0x1B7) > 1'), @('sub_000A7B90', 'esi', 1, 'Guile, delayed hyper', ' || MEM8(esi + 0x1B7) > 1'),
    @('sub_000A9930', 'eax', 1, 'Guile, team hyper', ' || MEM8(eax + 0x1B7) > 1'))) {
  $n = $w[0]; $r = $w[1]; $k = $w[2]; $t = $w[3]; $or = $w[4]
  Edit-Sub $n "arcade rules: $t" {
    param($c)
    $c = Edit-Lines $c $n "(?m)^    (?=MEM8\($r \+ 0x1B7\) = )" $k { param($m) "    if (!mvc2_arcade_rules()$or) " }
    return (Sub1 $c "(?m)^(?=void $n\(void\)\r?$)" "extern int mvc2_arcade_rules(void); /* arcade rules: $t keeps the strength */`n" "$t head")
  }
}
# Sound chip registers named by a constant address (0xFE800000-0xFE87FFFF): call the APU instead of faulting into it
# (toolkit xbox_ApuRead32/xbox_ApuWrite32). The music thread writes a dozen per voice per pass; a fault costs microseconds.
foreach ($f in Get-ChildItem (Join-Path $PSScriptRoot '..\src\recomp\gen\recomp_*.c')) {
  $c = [IO.File]::ReadAllText($f.FullName)
  if (-not ($c.Contains('MEM32(-2') -or $c.Contains('MEM32(0xFE8'))) { continue }
  $script:apuN = 0
  $adr = { param($s) if ($s[0] -eq '-') { [uint32]([int64]4294967296 + [int64]$s) } else { [Convert]::ToUInt32($s.TrimEnd('u').Substring(2), 16) } }
  $isApu = { param($s) $a = & $adr $s; ($a -ge [uint32]4269801472) -and ($a -lt [uint32]4270325760) }
  $num = '(-\d{8,10}|0x[0-9A-Fa-f]{8}u?)'
  $c = [regex]::Replace($c, "(?m)^(    )MEM32\($num\) = ([^;\r\n]+);", [Text.RegularExpressions.MatchEvaluator]{ param($m)
    if (-not (& $isApu $m.Groups[2].Value)) { return $m.Value }
    $script:apuN++; '{0}{{ extern void xbox_ApuWrite32(uint32_t, uint32_t); xbox_ApuWrite32(0x{1:X8}u, {2}); }}' -f $m.Groups[1].Value, (& $adr $m.Groups[2].Value), $m.Groups[3].Value })
  $c = [regex]::Replace($c, "(?m)^(    )(\w+) = MEM32\($num\);", [Text.RegularExpressions.MatchEvaluator]{ param($m)
    if (-not (& $isApu $m.Groups[3].Value)) { return $m.Value }
    $script:apuN++; '{0}{{ extern uint32_t xbox_ApuRead32(uint32_t); {1} = xbox_ApuRead32(0x{2:X8}u); }}' -f $m.Groups[1].Value, $m.Groups[2].Value, (& $adr $m.Groups[3].Value) })
  if ($script:apuN) { [IO.File]::WriteAllText($f.FullName, $c, $enc); "$($f.Name) : $($script:apuN) sound chip accesses called directly" }
}
if ($DpcGuard) {   # opt-in: P0 alone gave 0 crashes / 80 loaded launches; P1 can touch a stale ED, so it is not default
Edit-Sub 'sub_002C6908' 'mvc2_cancel_notfound' {
  param($c)
  $c = Sub1 $c '(loc_002C6931: ;\r?\n    ecx = MEM32\(ebx \+ 0x42C\);\r?\n    eax = MEM32\(ecx \+ 0x24\);\r?\n)' ('$1    if (eax == ecx) { extern void mvc2_cancel_selflink(uint32_t); mvc2_cancel_selflink(ecx); eax = 0; } /* mvc2: self-linked cancel node */' + "`n") 'a pop'
  $c = Sub1 $c '(    MEM32\(ebp \+ -16\) = eax;\r?\n)(    if \(CMP_EQ\(_fa, _fb\)\) goto loc_002C699B;)' ('$1    if (eax == (MEM32(esi + 4) & 0xFFFFFFF0u)) { extern void mvc2_cancel_notfound(uint32_t,uint32_t); mvc2_cancel_notfound(ecx, esi); goto loc_002C69DB; } /* mvc2: empty ED */' + "`n" + '$2') 'b empty ED'
  $c = Sub1 $c '(loc_002C6998: ;\r?\n)(    ebx = MEM32\(ebp \+ -8\);)' ('$1    if (eax == ebx) { extern void mvc2_cancel_notfound(uint32_t,uint32_t); mvc2_cancel_notfound(ecx, esi); ebx = MEM32(ebp + -8); goto loc_002C69DB; } /* mvc2: walk reached the tail */' + "`n" + '$2') 'c tail'
  return $c
}
}
if ($Hoplat) {   # diagnostic only: publish->guest completion latency probe ([HOPLAT])
Edit-Sub 'sub_002C685C' 'mvc2_done_hook' {
  param($c)
  return (Sub1 $c '(loc_002C685C: ;\r?\n)(    PUSH32\(esp, ebp\);)' ('$1    { extern void mvc2_done_hook(uint32_t); mvc2_done_hook(edx); }' + "`n" + '$2') 'hoplat')
}
}
