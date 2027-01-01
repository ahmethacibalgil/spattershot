# How many secrets does SpatterShot cover?

SpatterShot draws made-up secrets as text, reads the image with the text recognition of the computer, and counts a secret as covered only when at least 98% of its pixels are hidden. The measurement is written in Blood (`app/accuracy.blood`), and you can run it yourself:

```bash
spattershot --accuracy        # add --all to list the misses of the second group too
```

It uses 70 secrets and 50 ordinary lines, each as 14 px and 28 px text, light and dark. The secrets are in two groups. The first one was used to improve the rules. The second one was written at the same time but not looked at while changing the rules, so it is the more honest number. These are small images with at most 8 lines of text. For long and very large ones, see below.

| 2026-12-28 | First group | Second group | False alarms |
|---|---|---|---|
| macOS, rules of 1.1.1 | 95 of 152 (63%) | 81 of 128 (63%) | 0 of 200 |
| macOS, now | 152 of 152 (100%) | 116 of 128 (91%) | 0 of 200 |
| Linux (Tesseract), now | 150 of 152 (99%) | 106 of 128 (83%) | 0 of 200 |

## Large and long images

Measured on 2026-12-30 with macOS 27.2.1 (Apple M4). Before the fix, macOS text recognition returned few lines or none for the long images, without reporting an error. On the 5120x2880 images it read most lines, but about a quarter of the secrets were missed. On macOS, the app now reads a large image in overlapping parts, and reads a part again in halves when nothing was found in it.

On macOS, text recognition also returned few lines or none for screens of ordinary size that are full of similar lines, such as log files. Since 2027-01-01, a second detector, which only finds where text is, checks the result: rows that were not read are read again, a few at a time. When some text still cannot be read, the app says so and does not call the image clean.

| Image | Secrets covered, before | Secrets covered, now | Lines read, before | Lines read, now | False alarms, now |
|---|---|---|---|---|---|
| 1440x4000 sparse | 5 of 46 | 46 of 46 | 13 of 92 | 92 of 92 | 0 of 46 |
| 1440x4000 dense | 0 of 190 | 190 of 190 | 0 of 378 | 378 of 378 | 0 of 188 |
| 2880x12000 sparse | 0 of 70 | 70 of 70 | 1 of 140 | 140 of 140 | 0 of 70 |
| 2880x12000 dense | 0 of 284 | 284 of 284 | 0 of 568 | 568 of 568 | 0 of 284 |
| 5120x2880 sparse | 35 of 48 | 48 of 48 | 91 of 96 | 107 of 96 | 0 of 48 |
| 5120x2880 dense | 156 of 202 | 202 of 202 | 390 of 402 | 402 of 402 | 0 of 200 |

"Lines read" counts what text recognition returned. A line that it splits counts more than once, so the number can be higher than the number of lines drawn, as in 97 of 96.

Parts that overlap can read the same line differently. Since 2027-01-01, the app searches all of these readings for secrets, not only the one that it shows.

The same text on harder images: 14 px in three dense columns, which fills the screen of a laptop, and 28 px under slanted half transparent watermarks:

| Image | Secrets covered | False alarms |
|---|---|---|
| 2880x1800, small text | 227 of 252 (166 before rows were read again) | 0 of 252 |
| 3024x1964, many small watermarks | 32 of 34 | 0 of 34 |
| 3840x2160, many small watermarks | 46 of 50 | 0 of 50 |
| 3840x2160, fewer small watermarks | 33 of 34 | 0 of 32 |
| 2880x4000, one large watermark | 70 of 70 | 0 of 70 |

**Look at every long or very large image, and every screen full of similar lines, yourself before you share it.** On macOS, full-screen captures larger than 2880x1800 count as very large. Text recognition can misread or skip a line, and it can miss more lines when there is slanted text, such as a watermark. The app notices many skipped lines, but not a misread one, and not every skipped one. It can then say "Clean capture" or "no secrets detected", or count only the secrets that it found, although a secret is still visible.

These numbers are for the first group only, the one that was used to improve the rules. Expect fewer secrets covered and some false alarms with other text.

Each image is filled with the text of the first group, a secret and an ordinary line in turn. The text is 14 px on 1440x4000 and 28 px on the other two, in one column, or three on 5120x2880. Dense lines are 1.5 times the text size apart, sparse lines 6 times. Every number is the light and the dark version together. Misses on large images are only counted, not listed.

These images were not measured on Windows or Linux, so check long images there with extra care.

## What it still misses

- **Long random keys on Linux.** Tesseract misreads them most often: in the second group only 11 of 20 API keys were fully covered. Look at such images yourself before you share them.
- **Passwords in a sentence**, such as `Your password is ...`, and passwords of letters only.
- **Names, addresses, and faces.** There are no rules for them.

## Limits of this measurement

The text is drawn in one clean font, not taken from real screens, and one author wrote both groups. Windows was not measured. Expect lower numbers on small, blurred, or decorated text.
