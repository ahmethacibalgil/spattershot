# How many secrets does SpatterShot cover?

SpatterShot draws made-up secrets as text, reads the image with the text recognition of the computer, and counts a secret as covered only when at least 98% of its pixels are hidden. The measurement is written in Blood (`app/accuracy.blood`), and you can run it yourself:

```bash
spattershot --accuracy        # add --all to list the misses of the second group too
```

It uses 70 secrets and 50 ordinary lines, each as 14 px and 28 px text, light and dark. The secrets are in two groups. The first one was used to improve the rules. The second one was written at the same time but not looked at while changing the rules, so it is the more honest number.

| 2026-12-28 | First group | Second group | False alarms |
|---|---|---|---|
| macOS, rules of 1.1.1 | 95 of 152 (63%) | 81 of 128 (63%) | 0 of 200 |
| macOS, now | 151 of 152 (99%) | 116 of 128 (91%) | 0 of 200 |
| Linux (Tesseract), now | 150 of 152 (99%) | 106 of 128 (83%) | 0 of 200 |

## What it still misses

- **Long random keys on Linux.** Tesseract misreads them most often: in the second group only 11 of 20 API keys were fully covered. Look at such images yourself before you share them.
- **Passwords in a sentence**, such as `Your password is ...`, and passwords of letters only.
- **Names, addresses, and faces.** There are no rules for them.

## Limits of this measurement

The text is drawn in one clean font, not taken from real screens, and one author wrote both groups. Windows was not measured. Expect lower numbers on small, blurred, or decorated text.
