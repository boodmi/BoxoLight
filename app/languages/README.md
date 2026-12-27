# Languages

The texts of BoxoLight are written in English in the code. Every other language is one JSON file in this folder:

```json
{
    "language": "Русский",
    "strings": {
        "Connect": "Подключиться",
        "Connecting to %1…": "Подключение к %1…"
    }
}
```

- The file name is the code of the language: `ru.json`, `de.json`, `pt_BR.json`. BoxoLight picks the file that
  matches the language of the system and falls back to English; the choice can be changed in
  Settings → Program → Language.
- `"language"` is the name shown in the settings, written in the language itself.
- In `"strings"` the left-hand side is the English text from the code — do not change it. Translate the right-hand
  side. Keep `%1`, `%2` (values put in by the program) and `\n` (a line break). A translation left empty is shown
  in English.
- A few keys end with `|note`, for example `"Disconnect|someone else"`: the same English text is used in two places
  that may need different words. The note is not shown.

## Adding a language

1. Copy `ru.json` to `<code>.json` and translate it, or start from an empty file:
   `scripts/update-languages.py --new de Deutsch`.
2. Try it without building: put the file into a `languages` folder next to the program (`BoxoLight.exe`, or
   `/opt/boxolight/` on Ubuntu) and restart BoxoLight. A file there wins over the built-in one with the same name.
3. Open a pull request with the file. Every `*.json` in this folder is built into the program automatically.

## Keeping the files in step with the code

`scripts/update-languages.py` reads the code and updates every file here: adds new texts with an empty translation,
drops the ones that are gone, and lists what is not translated. `scripts/update-languages.py --check` changes
nothing and fails if a file is out of step.

In the code a text is wrapped into `qsTr("...")` in QML, `tr("...")` in QObject classes and `Tr("...")` elsewhere
(`app/backend/boxolang.h`).
