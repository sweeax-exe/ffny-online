# A speech file that is not there (2026-12-29, crash b6e30a of build 130)

A player's game crashed in the entrance of a Story fight: `sub_001E7CD0`, which walks a speech stream from block to block,
ran out of memory. The file it should have played was `speech\streams\intro\116.asf`, which does not exist.

## How a missing file is reported

The entrance and victory lines (`sub_00038440`, `sub_0003C400`) are read into the audio code's work buffer (`[0x33E9E4]`,
0x96000 bytes, shared with the shops' lines and the music's overlays), ordered with `sub_0001ADD0`. When the file cannot be
opened, `sub_001E64A0` ends the order at once, and its callback `sub_0001AA10` enters it in the load table like any other:
done, the buffer's address, size 0. The callers (`sub_00034CF0`, `sub_00034E10`) do not ask for the size. They play what
the buffer holds.

Here that was a shop's line from before (`Gym_Greet01.asf`), and the other fighter's line had been read over its rear part
at +0x25800. The walk has no limit, it ends at the block `SCEl` only. It met the middle of the new line, took audio data for
a length and left the memory.

The game does know a line that did not come: with no address nothing is played and the fight goes on. It now gets that
answer (`src/hooks/speech_files.c`) for a file that is missing or has no end block. Only orders into the work buffer are
touched. Also, nothing is played from that buffer that has no end in it (`sub_0001D1F0`). `RECOMP_SPEECH_FILES=game` turns
both off.

`[FILE] ... speech\streams\intro\025.asf FAILED` in a log is not a missing file. The game looks for a loose file first and
then takes the line from `audio\speech2.viv`.

## Where 116 came from

`sub_0003E170` takes a created fighter's voice from the table at `0x28E48C`, with the profile's voice (1 to 6) as the index.
Entry 0 is 116 and has no files. The player's fighter had no profile any more: a watched fight had taken it away
(`created_fighter.c`, build 131), so the voice was read from address 0x13C, which is 0. A profile with voice 0, or one
above 6, ends up the same way. A voice number that cannot have files (outside 0 to 99 and 500 to 599) now becomes the first
created voice before the banks are loaded.

Unit test: `tests/unit/test_missing_speech_native.py`.
