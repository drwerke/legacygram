# Translating Legacygram

The app is translated with plain `Localizable.strings` files, one folder per language. English (`en`) is the reference.
See the status table below. You do not need a Mac, Xcode or a device to translate: a text editor and Python 3 are enough.

## Status

| Language | Code | Coverage | Status |
|---|---|---|---|
| English | `en` | reference | source text |
| Italian | `it` | 100% | complete |
| German | `de` | 100% | machine-assisted, needs native review (informal "du") |
| French | `fr` | 100% | machine-assisted, needs native review (formal "vous") |
| Spanish | `es` | 100% | machine-assisted, needs native review (informal "tú") |

Native speakers are welcome to correct de/fr/es by pull request (see "Send it").

## Add a language

1. Pick the language code, the name of the folder that iOS 6 looks for: `de`, `fr`, `es`, `pt-PT`, `pt`, `ru`, `zh-Hans`...
   (iOS 6 knows `zh-Hans` / `zh-Hant`, `pt` and `pt-PT`, and plain two-letter codes.)
2. Create the skeleton:

       make -C ios newlang CODE=de          # or: python3 ios/tools/new_language.py de ios/TGLApp

   This writes `ios/TGLApp/de.lproj/Localizable.strings` and `InfoPlist.strings` with every English string as a comment above an
   empty `""`, and adds `de` to `CFBundleLocalizations` in `ios/TGLApp/Info.plist`. An empty value shows the English text in the
   app, so a half-finished translation is safe to run.
3. Fill in the empty values. Rules:
   - Keep the placeholders: `%@` (text), `%ld` / `%d` (numbers), in the same order as English. If your grammar needs another order,
     use positional ones in all of them: `%2$@ ... %1$ld`. `%%` is a literal percent sign.
   - Keep `\n` (new line) and `\"` (quote) where English has them. Do not translate the keys (left side).
   - Short strings matter: tab bar, buttons and navigation titles are narrow on a 3.5" screen.
   - "Telegram" stays "Telegram"; the app name stays "Legacygram". Keep the "unofficial app" texts honest in your language.
   - Write the file as UTF-8. Do not use machine translation without reading the result: wrong text in a login screen is a risk.
4. Check:

       make -C ios lint

   Errors (red) must be fixed: a key that does not exist in English, wrong placeholders, a language missing from
   `CFBundleLocalizations`. Warnings are the to-do list: `untranslated (empty)` and `missing key` fall back to English at run time.
5. Test it (below), then send it (below).

## Plural forms

iOS 6 has no `.stringsdict`, so the app has its own helper (`TGLPlural`, rules in `core/tgl_plural.c`, the CLDR plural rules).
A message with a number is stored as several keys, `<name>.<form>`, for example:

    "chat.members.count.one"   = "%ld member";
    "chat.members.count.other" = "%ld members";

The forms a language needs follow the CLDR rules, and `make newlang` creates exactly those:

| Languages | Forms |
|---|---|
| ja zh ko vi th id ms | `other` |
| en de nl sv da nb fi it es ca el hu tr bg et | `one` (n = 1), `other` |
| fr pt | `one` (0 and 1), `other` |
| ru uk be | `one` (1, 21, 31 but not 11), `few` (2-4, 22-24 but not 12-14), `many` (0, 5-20, 25-30...), `other` |
| pl | `one` (1), `few` (2-4, 22-24 but not 12-14), `many` (everything else), `other` |
| cs sk | `one` (1), `few` (2-4), `other` |
| hr sr bs | `one`, `few`, `other` (same rule as Russian for one and few) |
| ar | `zero`, `one`, `two`, `few` (3-10, mod 100), `many` (11-99, mod 100), `other` |
| he | `one`, `two`, `other` |

Always write the number placeholder in every form (`%ld`), even in `one`: in Russian `one` is also used for 21. `other` is
always required; a missing form falls back to `other`. The rule table is in `core/tgl_plural.c`; if your language is not there,
open an issue (it falls back to the English rule until it is added). `make test` checks the table against the lint tool.

## Dates, times, numbers, country names

These are not in the strings files: they come from the system locale (`NSDateFormatter` with a template, `NSLocale`), so they
already look right in every language iOS 6 supports. The language chosen in Settings does not change them. The chat list and
"last seen" texts put the formatted time into your sentence (`status.today`: "last seen today at %@").

## Info.plist texts

`InfoPlist.strings` holds the permission explanations iOS shows (photo library, camera, contacts, microphone) and the name of the
icon on the home screen (`CFBundleDisplayName`, normally "Legacygram").

## Language in the app

Settings > Language lists "System" and every language in the bundle, each written in its own language (the name comes from
iOS itself, nothing to translate). The choice is saved and applied at the next launch of the app. How it works: at start the
main bundle is swapped for a subclass that reads the chosen `.lproj` and, key by key, falls back to English
(`TGLLanguage`). "System" follows the device language list as iOS does, with the same per-key fallback.

## Test it

- Quick check without a device: `make -C ios lint` and `make all test` at the repository root.
- On a device or simulator: set the device language to yours (Settings > General > International), or leave the device as it is and
  pick the language in the app (Settings > Language, then close and reopen the app).
- Look at: long words in buttons and the tab bar, the chat list (dates, "last seen"), the member counts and the "forward N
  messages" confirmation with numbers like 1, 2, 5, 11, 21, 22, the login screens and the error messages.
- Build: `make -C ios release` makes a neutral `.ipa` with no api_id/api_hash (see `docs/BUILD_IOS.md`, in Italian).

## Right-to-left languages (Arabic, Hebrew, Persian)

iOS 6 has limited right-to-left support and the layout is **not** mirrored by the app. What works and what does not:

- Works: the text of a message, a name or a title is shown in the right direction by the system text engine (Unicode bidi); numbers and
  Latin words inside Arabic text are placed correctly; the keyboard and the text field follow the keyboard language. The plural
  rules and strings can be translated.
- Does not work: the navigation bar, the back button, the tab bar order, table cells (the avatar and the text stay on the left),
  bubbles (own messages on the right, others on the left, whatever the language), swipe directions and the layout of the chat input.
  iOS 6 has no `semanticContentAttribute`, no leading/trailing edges and no automatic mirroring.
- So an Arabic or Hebrew translation is welcome and usable, but the screens remain left-to-right. Mirroring would mean laying out
  every custom-drawn view (`TGLChatViews`, `TGLDialogsViewController`) twice; this is not planned for now.

## Send it

- Open a pull request (or an issue with the files attached) with the new `ios/TGLApp/<code>.lproj/` folder and the one-line change in
  `Info.plist`. Mention your language, your name if you want to be credited, and whether you tested it on a device.
- The pull request must pass `make -C ios lint` without errors. Do not touch other files, and never include `TGLSecrets.h`,
  an api_id or an api_hash.
- Translations are part of the project and published under the same license as the code.

## Note for the Italian translators

The Italian version is in `ios/TGLApp/it.lproj`: if you find a wrong or unnatural text, fix it there and open a pull request.
To add another language: `make -C ios newlang CODE=xx`, fill in the empty values, run `make -C ios lint`. Plurals use `.one` / `.other`
keys (see the table above); leave the placeholders (`%@`, `%ld`) as in English. The in-app language switch (Settings > Language)
takes effect at the next launch.
