# Writing

The rules for the text people read: the README, the manual, the help of the
screen and the messages. They are taken from ASD-STE100 (Simplified
Technical English): its writing rules, not its dictionary. In place of the
dictionary, disktool has the glossary below. `tests/test_docs.sh` holds the
text to the rules, as [Checks](#checks) says.

## Where the rules apply

| Rule                                   | README | Manual | Help and messages |
|----------------------------------------|--------|--------|-------------------|
| One word, one meaning                  | yes    | yes    | yes               |
| One instruction per step, as a command | yes    | yes    |                   |
| Steps of at most 20 words              | yes    |        |                   |
| Sentences of at most 25 words          | yes    | yes    | later             |
| At most three nouns in a row           | yes    | yes    | yes               |

The descriptions in `disktool.fish`, which fish shows beside each
completion, count as help. The manual has no numbered steps, and no limit
on its words (D22). It says what disktool does and how to use
it; how the code works is in [development.md](development.md), and the
reasons for each choice are in [plan.md](plan.md). The messages keep to
the word rules now. Their sentences are shortened as they are rewritten.
The rules do not apply to the documents in `docs/`, code comments,
identifiers or test names, where precision comes first.

## The rules

- **One word, one meaning.** Each term in the [glossary](#glossary) has one
  meaning, and each meaning has one term. A new term goes into the glossary
  in the same change. A word that was given up goes into
  [Retired words](#retired-words).
- **Steps.** A numbered step gives one instruction, as a command ("Run
  `make`."), in at most 20 words. A condition comes first ("If the disk is
  in use, ...").
- **Sentences.** A sentence has at most 25 words. Split at "and", "so" or ";"
  when the parts are separate facts.
- **Nouns.** At most three nouns in a row.
- **Voice.** Say who does what: "Apply saves the tables", not "the tables
  are saved".
- **Spelling.** UK spelling in everything people read. Names that cannot
  change, such as `NO_COLOR` or `fstype=`, stay as they are.

## Glossary

| Term                | Meaning |
|---------------------|---------|
| disk                | A whole disk, such as `sd0`, or a disk image. |
| disk image          | A file that holds a whole disk, given with `-f`. Short: image. |
| table               | The MBR or the GPT of a disk. |
| entry               | A partition in the table: `mbrN` or `gptN`. |
| extended entry      | The MBR entry that holds the logical entries (type 05, 0F or 85). |
| logical entry       | An entry in the extended entry: `mbr4` and up, in the order of the disk. |
| extended boot record | The sector that holds a logical entry and the place of the next record. |
| OpenBSD partition   | The entry of type OpenBSD (A6 in an MBR) that holds the disklabel. |
| disklabel           | OpenBSD's own table of partitions, in the OpenBSD partition, or on a disk with no table. |
| OpenBSD area        | The sectors that the disklabel can give to its partitions. |
| disklabel partition | A partition in the disklabel. |
| letter              | The name of a disklabel partition, `a` to `p`. `c` is the whole disk. |
| partition           | An entry or a disklabel partition. |
| free space          | Sectors that no partition holds. |
| filesystem          | FFS, FAT or ext2 on a partition. For `fs=`, swap counts as one too. |
| label               | The name in a FAT or ext2 filesystem (`label=`). |
| DUID                | The 16 hex digits that name a disklabel, as in `hw.disknames` and fstab. |
| in use              | Mounted, active swap, or a chunk of an attached softraid volume. disktool changes nothing in use. |
| operation           | One change, such as `create d size=8G`: one line of a FILE. |
| FILE                | A text file of operations, one on each line, for `disktool apply`. |
| queue               | The operations for one disk, in order. |
| preview             | The disk as it is after the queue. |
| step                | One thing that Apply does: a write of a table, a program such as newfs, a line of fstab. |
| Apply               | The run of the steps of a queue, after you type the name of the disk. |
| backup              | The tables of a disk, which Apply saves before its first write. |
| move                | An operation that gives a partition a new start, with its data. |
| piece               | The 1M of data that a move or copy writes at a time. |
| journal             | The file that records the pieces of a move that are done. |
| softraid volume     | A disk that bioctl makes of chunks: RAID 1 or CRYPTO. Short: volume. |
| chunk               | A partition of fstype RAID that holds a softraid volume, or part of one. |
| test build          | `disktool-test`, which writes only to the disks in `DISKTOOL_TEST_DISKS`. |
| refresh             | A new read of every disk on the screen (`ctrl-r`). The queues stay. |
| progress line       | The line under a base tool that runs for more than 2 seconds, on a terminal only. |
| completion          | A word that the fish shell offers when you press Tab: a command, an option, a disk or a file. |

## Retired words

Matched without regard to case, in the README, the manual, the code's
string literals and the descriptions in `disktool.fish`. Comments,
identifiers and the documents in `docs/` may keep them.

| Retired           | Use        | Why                                               |
|-------------------|------------|---------------------------------------------------|
| `partition table` | table      | A second name for the table.                      |
| `volume name`     | label      | Volume is the softraid volume.                    |
| `file system`     | filesystem | One word, as in the names of the tools.           |
| `slice`           | partition  | Other systems use it for an MBR entry.            |

## Checks

`tests/test_docs.sh`, which `make test` runs, checks that:

- the README's sentences have at most 25 words, and its numbered steps are
  one sentence of at most 20 words (`tests/sentence_check.awk`, given the
  README's prose by `tests/md_prose.awk`);
- the manual's sentences have at most 25 words (`tests/sentence_check.awk`,
  given the prose of the manual as `mandoc` shows it by
  `tests/man_prose.awk`);
- the retired words above stay out of the README, the manual, the code's
  string literals and the descriptions in `disktool.fish`, with the manual
  read as `mandoc` shows it, so that a phrase split over two lines of its
  source still counts;
- every command and every operation of the program is in the manual and in
  the README, and every key of the screen's help is in the manual;
- the files the README and these documents name exist, and their links work;
- the README, the manual, the help and `disktool.fish` use UK spelling;
- the limits in this document are the limits the check uses.
