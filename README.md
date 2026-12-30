# MPQExtractor

A command-line tool to extract files from MPQ archives (used by Blizzard games).

Works on MacOS X, Linux and Windows.


## IN CASE OF ERROR (COMPILATION PROBLEMS / EXTRACTION ISSUES)

Most of the compilations problems and failures to extract a file from a MPQ archive can be solved by
**updating the version of StormLib used**:

    $ cd StormLib
    $ git pull origin master


## Dependencies

The following libraries are necessary to build the extractor:

* StormLib (http://www.zezula.net/en/mpq/stormlib.html), MIT License, free to use -
  included as a GIT submodule
* SimpleOpt 3.4 (http://code.jellycan.com/simpleopt/), MIT License - part of the
  distribution

To download the StormLib submodule, do:

    somewhere$ cd <path/to/the/source/of/MPQExtractor>
    MPQExtractor$ git submodule init
    MPQExtractor$ git submodule update


## Compilation

Requires <a href="http://www.cmake.org/">cmake</a> to build:

    $ mkdir build
    $ cd build
    $ cmake <path/to/the/source/of/MPQExtractor>
    $ cmake --build .

The executable will be put in build/bin/

**Windows**:
To specify the compiler and build in Release mode:

    mkdir build
    cd build
    cmake <path/to/the/source/of/MPQExtractor> -G "Visual Studio 15 2017 Win64" 
    cmake --build . --config Release


## Usage

See `MPQExtractor --help` for more details. All the examples below are shown using the World of Warcraft 4.3 files, as of Jan 2012.

**Retrieve the list of files in a MPQ archive:**

    $ MPQExtractor -l list.txt /path/to/art.MPQ
    $ cat list.txt
    art-md5.lst
    Cameras\Abyssal_Maw_CameraFly_01.M2
    Cameras\Abyssal_Maw_CameraFly_0100.skin
    Cameras\FlyBy_Maelstrom.M2
    ...


**Search all the *.M2 files in a MPQ archive:**

    $ MPQExtractor -s *.M2 /path/to/art.MPQ
    Opening 'path/to/art.MPQ'...

    Searching for '*.M2'...

    Found files:
      - PARTICLES\LoginFX.m2
      - Character\Worgen\Male\WorgenMale.M2
      - Character\Worgen\Female\WorgenFemale.M2
      - Character\Goblin\Female\GoblinFemale.M2
    ....


**Extract a specific file from a MPQ archive:**

**IMPORTANT:** Note that the file name is enclosed in "". This is to prevent the shell
to try to interpret the backslashes (\\) as the start of an escape sequence, which would
result in invalid file names.

    $ mkdir out
    $ MPQExtractor -e "Character\Worgen\Male\WorgenMale.M2" -o out /path/to/art.MPQ
    Opening '/path/to/art.MPQ'...

    Extracting files...

    $ ls out/
    WorgenMale.M2


**Extract some specific files from a MPQ archive, preserving the path hierarchy found
inside the MPQ archive:**

    $ mkdir out
    $ MPQExtractor -e "Character\Worgen\Male\WorgenMale*" -f -o out /path/to/art.MPQ
    Opening '/path/to/art.MPQ'...

    Searching for 'Character\Worgen\Male\WorgenMale*'...

    Found files:
      - Character\Worgen\Male\WorgenMale.M2
      - Character\Worgen\Male\WorgenMaleSkin00_03.blp
      - Character\Worgen\Male\WorgenMaleSkin00_01.blp
      - Character\Worgen\Male\WorgenMaleSkin00_05.blp
      - Character\Worgen\Male\WorgenMaleNakedPelvisSkin00_05.blp
    ...

    Extracting files...

    $ ls out/Character/Worgen/Male/
    WorgenMale.M2
    WorgenMale00.skin
    WorgenMale0060-00.anim
    WorgenMale0060-01.anim
    WorgenMale0061-00.anim
    WorgenMale0062-00.anim
    WorgenMale0064-00.anim
    WorgenMale0065-00.anim
    WorgenMale0066-00.anim
    WorgenMale0067-00.anim
    WorgenMale0068-00.anim
    WorgenMale0069-00.anim
    WorgenMale0069-01.anim
    ...


**Apply some patches before extracting a specific file from a MPQ archive:**

    $ mkdir out
    $ MPQExtractor -p /patches/wow-update-*.MPQ  \
                   /patches/wow-update-base-1*.MPQ  \
                   --prefix base
                   -e "Character\Worgen\Male\WorgenMale.M2"  \
                   -o out /path/to/art.MPQ
    Opening '/path/to/art.MPQ'...
    Applying patch '/patches/wow-update-13164.MPQ'...
    Applying patch '/patches/wow-update-13205.MPQ'...
    Applying patch '/patches/wow-update-13287.MPQ'...
    Applying patch '/patches/wow-update-13329.MPQ'...
    Applying patch '/patches/wow-update-13596.MPQ'...
    Applying patch '/patches/wow-update-13623.MPQ'...
    Applying patch '/patches/wow-update-base-13914.MPQ'...
    Applying patch '/patches/wow-update-base-14007.MPQ'...
    Applying patch '/patches/wow-update-base-14333.MPQ'...
    Applying patch '/patches/wow-update-base-13914.MPQ'...
    Applying patch '/patches/wow-update-base-14007.MPQ'...
    Applying patch '/patches/wow-update-base-14333.MPQ'...

    Extracting files...

    $ ls out/
    WorgenMale.M2

**Apply patches with different bases, extract files in lowercase:**

    $ mkdir out
    $ MPQExtractor -p /patches/wow-update-13164.MPQ,base  \
                    /patches/wow-update-13205.MPQ,base  \
                    /patches/wow-update-base-13914.MPQ
                    -e "World\Minimaps\*" -f -c -o out  \
                    /path/to/art.MPQ
    Opening '/path/to/art.MPQ'...
    Applying patch '/patches/wow-update-13164.MPQ' (prefix 'base')...
    Applying patch '/patches/wow-update-13205.MPQ' (prefix 'base')...
    Applying patch '/patches/wow-update-base-13914.MPQ' (no prefix)...

    Extracting files...

    $ ls out/
    world/

**Record where each extracted file was written:**

    $ MPQExtractor -e "*" -o out --report out.tsv map.w3x
    $ cat out.tsv
    written	war3map.w3i	war3map.w3i
    written	war3mapImported\\icon.blp	icon.blp
    renamed	ReplaceableTextures\\icon.blp	icon (2).blp
    duplicate	war3mapImported\\\\icon.blp	icon.blp
    failed	missing.txt	

`--report <FILE>` writes one line per file matched by `-e`, in the order they are extracted:
`<status>`, the name of the entry in the archive, and the path it was written to, relative to
`--dest` with `/` separators (empty when nothing was written), separated by tabs. A backslash, tab,
carriage return or newline inside a name or path is written as `\\`, `\t`, `\r` or `\n` (so the
archive name `a\b.txt` appears as `a\\b.txt`); other bytes are written as they are, so the path
column matches the file name on disk byte for byte. The statuses are:

- `written`: extracted to the path made from its name;
- `renamed`: an earlier file of the same run was already written to that path (two entries with the
  same name in different folders without `-f`, or names that differ only in case with `-c`), so this
  one was written next to it as `name (2).ext`, `name (3).ext`, ...;
- `duplicate`: the entry points at the same data as an entry written in this run (several
  hash-table entries can point at one block; map protectors and some editors do this), so it is not
  written again; the path is that of the file already written;
- `failed`: the entry could not be extracted. Storm creates the file before reading the entry, so a
  failed read can leave a partial (often empty) file; its path is given if so, and empty otherwise.
  Such a file is kept as before and not written over by a later entry.

Renaming happens whether or not `--report` is given: an entry is never written over a file that an
earlier entry of the same run wrote. Files that were in `--dest` before the run are overwritten as
before.

Which entry gets a path is decided before anything is written. An entry whose name reads the same as
its path (no leading, trailing or doubled separator, no `.` or `..` component, no drive prefix, no
control character), such as `war3map.w3i`, is extracted before entries whose names don't, such as
`\war3map.w3i`, whatever their order in the archive; among those, the archive's order is kept. So
where two entries with different data land on one path, the plain name is written there and the other
is `renamed`; and of the entries that share one block, the plain name is `written` and the others are
its `duplicate`s. Storm names a block once, so each entry that shares a block is reported under its
own name from the archive's `(listfile)` or `-a` list where one leads to it, and under the block's
name otherwise. An encrypted block counts as the same data only for names with the same last
component (its key is made from it). A name with several locales has one hash-table entry per
locale, normally each with its own block: those are not duplicates and are extracted as before.
With patches applied (`-p`), blocks are not compared and every entry is written on its own.

**Extract several files by name in one run:**

    $ MPQExtractor -e "war3map.w3i" -e "war3mapImported\icon.blp" -o out map.w3x

`-e` can be repeated for names without `*` or `?`. Each is looked up by its name, in the order given.
A pattern can't be combined with other names, and `--search` can't be combined with an extraction.

For longer lists, or to choose where each file goes, use `--extract-names <FILE>` (`-` reads standard
input), with one JSON object per line:

    $ cat names.jsonl
    {"name": "war3map.w3i"}
    {"name": "war3mapImported\\icon.blp", "target": "icons/icon.blp"}
    $ MPQExtractor --extract-names names.jsonl -o out --report out.tsv map.w3x

`target` is optional and relative to `--dest`; components that would leave `--dest` are dropped. Without
it, the file goes where `-f` and `-c` put it. A malformed line or an unknown key stops the run before
anything is extracted.

With `--report`, there is one line per name, in the order given. Besides the statuses above:

- `missing`: the archive has no such entry; the run goes on;
- `unsafe`: nothing is left of the target (or name) once it is kept inside `--dest`;
- `too-large`: larger than `--max-size`, or than what is left of `--max-total`; the run goes on (a
  single `-e` name is still refused with exit code 255).

A name whose block was already written under an earlier name is a `duplicate` of that file, even if it
has a target of its own.


## License

MPQExtractor is is made available under the MIT License. The text of the license is in the file 'LICENSE'.

Under the MIT License you may use MPQExtractor for any purpose you wish, without warranty, and modify it if you require, subject to one condition:

>   "The above copyright notice and this permission notice shall be included in
>   all copies or substantial portions of the Software."

In practice this means that whenever you distribute your application, whether as binary or as source code, you must include somewhere in your distribution the
text in the file 'LICENSE'. This might be in the printed documentation, as a file on delivered media, or even on the credits / acknowledgements of the
runtime application itself; any of those would satisfy the requirement.

Even if the license doesn't require it, please consider to contribute your modifications back to the community.
